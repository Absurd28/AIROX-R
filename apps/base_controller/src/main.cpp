// SPDX-License-Identifier: Apache-2.0
// base_controller: the differential-drive base (controller.hpp) on the
// simulator's devices (hal_sim), for Linux and for Zephyr.
//
// Linux:  base_controller [--fault-injection] [locator]
//         router: the argument, AIROXR_ZENOH_LOCATOR, or the Kconfig default
//         operator key: AIROXR_OPERATOR_KEY, or the Kconfig default
//         action log on disk: AIROXR_ACTION_LOG (a path; none if unset),
//         rotated past AIROXR_ACTION_LOG_MAX_BYTES (default 64 MiB). A log
//         that fails its check stops the start: move it aside to begin anew.
// Zephyr: both from Kconfig (CONFIG_AIROXR_ZENOH_LOCATOR,
//         CONFIG_AIROXR_BASE_OPERATOR_KEY).
//
// Every action-log entry is also printed, as "log: <decision> <action>
// <target> <reason>", so a test or a person can see each refusal.
#include <array>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/hal_sim.hpp"
#include "airoxr/token.hpp"
#include "airoxr/watchdog.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "controller.hpp"

#ifdef __ZEPHYR__
#include "time_sync.hpp"
#else
#include "airoxr/action_log_file.hpp"
#endif
#ifdef CONFIG_WIFI
#include "wifi_up.hpp"
#endif

namespace {

using airoxr::ActionRecord;
using airoxr::base::Controller;

constexpr const char* kRobot = "rover";
constexpr const char* kNode = "base_controller";

/// Forwards to the hash-chained log, and prints each entry.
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
#ifndef __ZEPHYR__
        if (file_ != nullptr) {
            // On disk first: if it cannot be kept, the broker refuses the action.
            const auto stored = file_->append(record);
            if (!stored) {
                std::printf("base_controller: the action log on disk failed (%s)\n",
                            airoxr::to_string(stored.error()));
                std::fflush(stdout);
                return stored;
            }
        }
#endif
        return log_.append(record);
    }

#ifndef __ZEPHYR__
    void set_file(airoxr::FileActionSink* file) noexcept { file_ = file; }
#endif

  private:
    airoxr::ActionLog<CONFIG_AIROXR_ACTION_LOG_ENTRIES> log_;
#ifndef __ZEPHYR__
    airoxr::FileActionSink* file_ = nullptr;
#endif
};

#ifndef __ZEPHYR__
airoxr::FileActionSink g_file_log;

/// Open the log file named by AIROXR_ACTION_LOG, if any. False stops the start.
bool open_file_log(PrintingLog& log) {
    const char* path = std::getenv("AIROXR_ACTION_LOG");
    if (path == nullptr || *path == '\0') {
        return true;
    }
    std::uint64_t max_bytes = 64ULL * 1024U * 1024U;
    if (const char* env = std::getenv("AIROXR_ACTION_LOG_MAX_BYTES")) {
        max_bytes = std::strtoull(env, nullptr, 10);
    }
    const auto opened = g_file_log.open(path, max_bytes);
    if (!opened) {
        std::printf(
            "base_controller: action log %s: %s; not starting (move it aside to begin a "
            "new log)\n",
            path, airoxr::to_string(opened.error()));
        return false;
    }
    const airoxr::FileLogScan& s = g_file_log.opened();
    std::printf("base_controller: action log %s, %llu entries, next sequence %llu%s\n", path,
                static_cast<unsigned long long>(s.records),
                static_cast<unsigned long long>(g_file_log.next_sequence()),
                s.torn_bytes != 0 ? ", an unfinished write cut off" : "");
    log.set_file(&g_file_log);
    return true;
}
#endif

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

std::atomic<bool> g_stop{false};
Controller* g_controller = nullptr;

void on_trip(const char* task, void* /*ctx*/) noexcept {
    if (g_controller != nullptr) {
        g_controller->on_watchdog_trip(task);
    }
}

// Static: zenoh-pico's session and these tables are too big for a Zephyr stack.
airoxr::ZenohTransport g_transport;
PrintingLog g_log;
std::array<airoxr::TrustedKey, 1> g_keys{};
std::array<airoxr::NonceSlot, 16> g_nonces{};

}  // namespace

int main(int argc, char** argv) {
    const char* locator = CONFIG_AIROXR_ZENOH_LOCATOR;
    const char* key_hex = CONFIG_AIROXR_BASE_OPERATOR_KEY;
    bool fault_injection = false;
#ifdef CONFIG_AIROXR_BASE_FAULT_INJECTION
    fault_injection = true;
#endif
#ifndef __ZEPHYR__
    if (const char* env = std::getenv("AIROXR_ZENOH_LOCATOR")) {
        locator = env;
    }
    if (const char* env = std::getenv("AIROXR_OPERATOR_KEY")) {
        key_hex = env;
    }
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--fault-injection") == 0) {
            fault_injection = true;
        } else {
            locator = argv[i];
        }
    }
    std::signal(SIGINT, [](int) { g_stop = true; });
    std::signal(SIGTERM, [](int) { g_stop = true; });
    if (!open_file_log(g_log)) {
        return 1;
    }
#else
    (void)argc;
    (void)argv;
#ifdef CONFIG_WIFI
    (void)airoxr::apps::wifi_up(30);
#endif
#ifndef CONFIG_AIROXR_APP_BUS_TIME
    airoxr::apps::sync_wall_clock();
#endif
#endif

    std::size_t key_count = 0;
    if (parse_key(key_hex, g_keys.at(0))) {
        key_count = 1;
    } else {
        std::printf("base_controller: no operator key; the base cannot be armed\n");
    }
    airoxr::TokenVerifier verifier(airoxr::Span<const airoxr::TrustedKey>(g_keys.data(), key_count),
                                   airoxr::Span<airoxr::NonceSlot>(g_nonces));
    airoxr::Broker broker(kNode, &verifier, g_log, &airoxr::pal::wall_ns);
    airoxr::TaskWatchdog watchdog(kNode, &g_log, &on_trip, nullptr);

    if (!g_transport.open(locator)) {
        std::printf("base_controller: cannot connect to %s\n", locator);
        return 1;
    }
#ifdef CONFIG_AIROXR_APP_BUS_TIME
    airoxr::apps::sync_wall_clock_from_bus(g_transport, 30);
#endif
    airoxr::Node node(kNode, g_transport, &broker, &watchdog);

    airoxr::hal::SimPwmOut left_fwd(g_transport, kRobot, "left_fwd");
    airoxr::hal::SimPwmOut left_rev(g_transport, kRobot, "left_rev");
    airoxr::hal::SimPwmOut right_fwd(g_transport, kRobot, "right_fwd");
    airoxr::hal::SimPwmOut right_rev(g_transport, kRobot, "right_rev");
    airoxr::hal::SimEncoder left_enc(g_transport, kRobot, "left_enc");
    airoxr::hal::SimEncoder right_enc(g_transport, kRobot, "right_enc");
    airoxr::hal::SimImu imu(g_transport, kRobot, "imu");
    airoxr::hal::Registry devices;
    bool ok = left_fwd.open() && left_rev.open() && right_fwd.open() && right_rev.open() &&
              left_enc.open() && right_enc.open() && imu.open();
    ok = ok && devices.add("left_fwd", left_fwd) && devices.add("left_rev", left_rev) &&
         devices.add("right_fwd", right_fwd) && devices.add("right_rev", right_rev) &&
         devices.add("left_enc", left_enc) && devices.add("right_enc", right_enc) &&
         devices.add("imu", imu);
    if (!ok) {
        std::printf("base_controller: cannot open the simulator's devices\n");
        return 1;
    }
    // The simulator's sensors become ready once its samples arrive. Wait a
    // while; after that, start() refuses and logs which one is missing.
    for (int i = 0; i < 100 && !(left_enc.ready() && right_enc.ready() && imu.ready()); ++i) {
        airoxr::pal::sleep_ns(100'000'000);
    }

    airoxr::base::Config config;
    config.fault_injection = fault_injection;
    static Controller controller(node, g_log, devices, config);
    g_controller = &controller;
    static airoxr::pal::PeriodicTask loop;
    if (!node.announce() || !watchdog.start(10'000'000)) {
        std::printf("base_controller: cannot start\n");
        return 1;
    }
    const auto started = controller.start(&loop);
    if (!started) {
        std::printf("base_controller: refused to start (see the log line above)\n");
        return 1;
    }
    std::printf("base_controller: ready on %s, robot %s%s\n", locator, kRobot,
                fault_injection ? ", fault injection on" : "");
    std::fflush(stdout);

    while (!g_stop) {
        airoxr::pal::sleep_ns(100'000'000);
    }
    controller.halt();
    loop.stop();
    watchdog.stop();
    const auto c = controller.counters();
    std::printf("base_controller: stopped (%u accepted, %u refused, %u deadman, %u trips)\n",
                c.accepted, c.refused, c.deadman, c.trips);
    g_transport.close();
    return 0;
}
