// SPDX-License-Identifier: Apache-2.0
// update_agent (Linux): the Linux rover's update path. It runs base_controller
// from the active slot, serves /update/begin, /update/chunk and /update/status
// (apps/common/updater.hpp, the same protocol and broker gate as the
// ESP32-S3), and gives a new image a test start before it becomes active
// (agent.hpp).
//
//   update_agent --state DIR [--install IMAGE] [--test-timeout SECONDS] [locator]
//
//   --state         the slots and the boot state (AIROXR_UPDATE_STATE)
//   --install       the first image, when DIR has none yet (a factory install)
//   --test-timeout  how long a new image has to confirm itself (default 30)
//   router: the argument, AIROXR_ZENOH_LOCATOR, or the Kconfig default;
//   base_controller inherits it, and AIROXR_OPERATOR_KEY.
//
// Installing is the hazardous action update/install, whose target is the
// image's SHA-256: refused (and logged) without the operator's signed token
// for exactly that image. The agent keeps base_controller running: if it
// exits, it is started again after a second.
//
// Every action-log entry is printed as "log: <decision> <action> <target>
// <reason>", and each step as "update_agent: ...", for the checks to read.
#include <sys/stat.h>
#include <sys/wait.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "agent.hpp"
#include "airoxr/broker.hpp"
#include "airoxr/token.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "updater.hpp"

namespace {

using airoxr::ActionRecord;
using namespace airoxr::update_agent;

constexpr const char* kNode = "update_agent";
constexpr std::size_t kCapacity = 64U * 1024U * 1024U;
constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::int64_t kNsPerMs = 1'000'000;

class PrintingLog final : public airoxr::ActionSink {
  public:
    airoxr::Result<std::uint64_t, airoxr::LogError> append(
        const ActionRecord& record) noexcept override {
        static constexpr std::array<const char*, 3> kDecisions = {"allow", "confirm", "deny"};
        const char* d = record.decision < kDecisions.size() ? kDecisions.at(record.decision) : "?";
        std::printf("log: %s %.*s %.*s %.*s\n", d, static_cast<int>(record.action.size()),
                    record.action.data(), static_cast<int>(record.target.size()),
                    record.target.data(), static_cast<int>(record.reason.size()),
                    record.reason.data());
        std::fflush(stdout);
        return log_.append(record);
    }

  private:
    airoxr::ActionLog<CONFIG_AIROXR_ACTION_LOG_ENTRIES> log_;
};

PrintingLog g_log;
airoxr::ZenohTransport g_transport;
std::array<airoxr::TrustedKey, 1> g_keys{};
std::array<airoxr::NonceSlot, 16> g_nonces{};
std::atomic<bool> g_stop{false};

/// The agent's own entries: allowed steps, and refusals or failures (deny).
void log_event(const char* action, const std::string& target, const char* reason) {
    ActionRecord record{};
    const std::int64_t wall = airoxr::pal::wall_ns();
    record.stamp.sec = static_cast<std::int32_t>(wall / kNsPerSecond);
    record.stamp.nanosec = static_cast<std::uint32_t>(wall % kNsPerSecond);
    record.action_class = ActionRecord::CLASS_READ;
    record.origin = ActionRecord::ORIGIN_LOCAL;
    record.decision = (std::strcmp(reason, "none") == 0) ? ActionRecord::DECISION_ALLOW
                                                         : ActionRecord::DECISION_DENY;
    bool ok = airoxr::msg_set(record.node, kNode);
    ok = airoxr::msg_set(record.action, action) && ok;
    ok = airoxr::msg_set(record.target, target.c_str()) && ok;
    ok = airoxr::msg_set(record.reason, reason) && ok;
    if (ok) {
        (void)g_log.append(record);
    }
}

bool parse_key(const char* hex, airoxr::TrustedKey& key) {
    if (hex == nullptr || std::strlen(hex) != 2 * key.public_key.size()) {
        return false;
    }
    for (std::size_t i = 0; i < key.public_key.size(); ++i) {
        std::array<char, 3> byte = {hex[2 * i], hex[2 * i + 1], '\0'};
        char* end = nullptr;
        const unsigned long v = std::strtoul(byte.data(), &end, 16);
        if (end != byte.data() + 2) {
            return false;
        }
        key.public_key.at(i) = static_cast<std::uint8_t>(v);
    }
    key.id = 1;
    return true;
}

/// Copy the factory image into slot a, and make it the active one.
bool install_first(const std::string& dir, const char* image) {
    std::FILE* in = std::fopen(image, "rbe");
    if (in == nullptr) {
        return false;
    }
    (void)::mkdir((dir + "/slot-a").c_str(), 0755);
    const std::string out_path = image_path(dir, 'a');
    std::FILE* out = std::fopen(out_path.c_str(), "wbe");
    bool ok = out != nullptr;
    std::array<char, 65536> buf{};
    while (ok) {
        const std::size_t n = std::fread(buf.data(), 1, buf.size(), in);
        if (n == 0) {
            ok = std::ferror(in) == 0;
            break;
        }
        ok = std::fwrite(buf.data(), 1, n, out) == n;
    }
    (void)std::fclose(in);
    if (out != nullptr) {
        ok = (std::fflush(out) == 0) && ok;
        ok = (std::fclose(out) == 0) && ok;
    }
    ok = ok && ::chmod(out_path.c_str(), 0755) == 0;
    return ok && save_state(dir, BootState{});
}

/// Report a boot step, and return the child that is running after it (or -1).
pid_t report(const PendingOutcome& o, const BootState& state) {
    if (!o.tested) {
        return o.pid;
    }
    if (o.result == TestResult::kConfirmed) {
        std::printf("update_agent: version %s passed its self-test; slot %c is active now\n",
                    o.version.c_str(), state.active);
        std::fflush(stdout);
        log_event("update/confirmed", o.version, "none");
        return o.pid;
    }
    std::array<char, 48> reason{};
    (void)std::snprintf(reason.data(), reason.size(), "reverted:%s", o.why);
    std::printf(
        "update_agent: the new image (version %s) was not confirmed (%s); slot %c stays "
        "active\n",
        o.version.empty() ? "unknown" : o.version.c_str(), o.why, state.active);
    std::fflush(stdout);
    log_event("health/update", o.version.empty() ? "unknown" : o.version, reason.data());
    return -1;
}

}  // namespace

int main(int argc, char** argv) {
    const char* locator = CONFIG_AIROXR_ZENOH_LOCATOR;
    std::string dir;
    const char* install = nullptr;
    int test_timeout_s = 30;
    if (const char* env = std::getenv("AIROXR_ZENOH_LOCATOR")) {
        locator = env;
    }
    if (const char* env = std::getenv("AIROXR_UPDATE_STATE")) {
        dir = env;
    }
    for (int i = 1; i < argc; ++i) {
        const bool has_value = i + 1 < argc;
        if (std::strcmp(argv[i], "--state") == 0 && has_value) {
            dir = argv[++i];
        } else if (std::strcmp(argv[i], "--install") == 0 && has_value) {
            install = argv[++i];
        } else if (std::strcmp(argv[i], "--test-timeout") == 0 && has_value) {
            test_timeout_s = std::atoi(argv[++i]);
        } else if (argv[i][0] == '-') {
            std::printf(
                "usage: update_agent --state DIR [--install IMAGE] [--test-timeout S] "
                "[locator]\n");
            return 2;
        } else {
            locator = argv[i];
        }
    }
    if (dir.empty() || test_timeout_s <= 0) {
        std::printf("update_agent: needs --state DIR (and a positive --test-timeout)\n");
        return 2;
    }
    if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
        std::printf("update_agent: cannot make %s: %s\n", dir.c_str(), std::strerror(errno));
        return 1;
    }
    // The child inherits the locator by name.
    (void)::setenv("AIROXR_ZENOH_LOCATOR", locator, 1);
    std::signal(SIGINT, [](int) { g_stop = true; });
    std::signal(SIGTERM, [](int) { g_stop = true; });

    BootState state;
    if (!load_state(dir, state)) {
        if (install == nullptr) {
            std::printf("update_agent: no image in %s yet (give one with --install)\n",
                        dir.c_str());
            return 1;
        }
        if (!install_first(dir, install) || !load_state(dir, state)) {
            std::printf("update_agent: cannot install %s into %s\n", install, dir.c_str());
            return 1;
        }
        std::printf("update_agent: installed %s into slot a\n", install);
    } else if (install != nullptr) {
        std::printf("update_agent: %s already has an image; --install ignored\n", dir.c_str());
    }

    std::size_t key_count = 0;
    if (parse_key(std::getenv("AIROXR_OPERATOR_KEY"), g_keys.at(0))) {
        key_count = 1;
    } else {
        std::printf("update_agent: no operator key; nothing can be installed\n");
    }
    airoxr::TokenVerifier verifier(airoxr::Span<const airoxr::TrustedKey>(g_keys.data(), key_count),
                                   airoxr::Span<airoxr::NonceSlot>(g_nonces));
    airoxr::Broker broker(kNode, &verifier, g_log, &airoxr::pal::wall_ns);

    const int timeout_ms = test_timeout_s * 1000;
    pid_t child = report(try_pending(dir, state, timeout_ms), state);
    std::string version = read_version(image_path(dir, state.active), 5000);
    if (version.empty()) {
        std::printf("update_agent: the active image (slot %c) gives no version\n", state.active);
        version = "unknown";
    }

    if (!g_transport.open(locator)) {
        std::printf("update_agent: cannot connect to %s\n", locator);
        stop(child, 2000);
        return 1;
    }
    airoxr::Node node(kNode, g_transport, &broker, nullptr);
    FileSlot slot(dir, kCapacity);
    airoxr::update::Config config;
    config.version = version.c_str();
    config.confirmed = true;  // only a confirmed image is ever the active one here
    airoxr::update::Updater updater(node, slot, g_log, config);
    if (!node.announce() || !updater.start()) {
        std::printf("update_agent: cannot set up its topics\n");
        stop(child, 2000);
        return 1;
    }
    std::printf("update_agent: ready on %s, version %s (slot %c)\n", locator, version.c_str(),
                state.active);
    std::fflush(stdout);

    std::int64_t next_status = 0;
    std::int64_t restart_at = 0;
    while (!g_stop) {
        const std::int64_t now = airoxr::pal::monotonic_ns();
        if (child < 0 && now >= restart_at) {
            child = spawn(image_path(dir, state.active), "");
            if (child < 0) {
                restart_at = now + kNsPerSecond;
            }
        }
        int status = 0;
        if (child > 0 && exited(child, &status)) {
            std::printf("update_agent: base_controller exited (status %d); starting it again\n",
                        WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            std::fflush(stdout);
            log_event("health/base", version, "exited");
            child = -1;
            restart_at = now + kNsPerSecond;
        }
        const bool force = now >= next_status;
        if (force) {
            next_status = now + kNsPerSecond;
        }
        updater.poll(force);
        if (updater.reboot_requested()) {
            std::printf("update_agent: a new image is written and verified; testing it\n");
            std::fflush(stdout);
            updater.poll(true);  // "rebooting", before going quiet for the test
            stop(child, 2000);
            child = -1;
            if (!load_state(dir, state)) {
                std::printf("update_agent: the boot state is unreadable; stopping\n");
                return 1;
            }
            child = report(try_pending(dir, state, timeout_ms), state);
            const std::string v = read_version(image_path(dir, state.active), 5000);
            version = v.empty() ? "unknown" : v;
            updater.reset(version.c_str(), true);
            restart_at = airoxr::pal::monotonic_ns();
            next_status = 0;
        }
        airoxr::pal::sleep_ns(5 * kNsPerMs);
    }
    stop(child, 2000);
    g_transport.close();
    std::printf("update_agent: stopped\n");
    return 0;
}
