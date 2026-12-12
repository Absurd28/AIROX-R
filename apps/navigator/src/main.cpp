// SPDX-License-Identifier: Apache-2.0
// navigator: drives the base to goals from wheel odometry (navigator.hpp).
// Linux only.
//
//   navigator [locator]
//   router: the argument, AIROXR_ZENOH_LOCATOR, or the Kconfig default
//   action log on disk: AIROXR_NAV_ACTION_LOG (a path; none if unset),
//   rotated past AIROXR_ACTION_LOG_MAX_BYTES (default 64 MiB). A log that
//   fails its check stops the start: move it aside to begin anew.
//
// Every action-log entry is also printed, as "log: <decision> <action>
// <target> <reason>", and every change of goal state as "nav: <state> <id>
// <reason>", so a test or a person can follow it.
#include <array>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/action_log_file.hpp"
#include "airoxr/broker.hpp"
#include "airoxr/watchdog.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "navigator.hpp"

namespace {

using airoxr::ActionRecord;
using airoxr::nav::Navigator;

constexpr const char* kNode = "navigator";

/// Writes each entry to the file (if any) first, then to the in-memory chain,
/// and prints it.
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
        if (file_ != nullptr) {
            const auto stored = file_->append(record);
            if (!stored) {
                std::printf("navigator: the action log on disk failed (%s)\n",
                            airoxr::to_string(stored.error()));
                std::fflush(stdout);
                return stored;
            }
        }
        return log_.append(record);
    }
    void set_file(airoxr::FileActionSink* file) noexcept { file_ = file; }

  private:
    airoxr::ActionLog<CONFIG_AIROXR_ACTION_LOG_ENTRIES> log_;
    airoxr::FileActionSink* file_ = nullptr;
};

airoxr::FileActionSink g_file_log;

bool open_file_log(PrintingLog& log) {
    const char* path = std::getenv("AIROXR_NAV_ACTION_LOG");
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
            "navigator: action log %s: %s; not starting (move it aside to begin a new "
            "log)\n",
            path, airoxr::to_string(opened.error()));
        return false;
    }
    std::printf("navigator: action log %s, %llu entries, next sequence %llu\n", path,
                static_cast<unsigned long long>(g_file_log.opened().records),
                static_cast<unsigned long long>(g_file_log.next_sequence()));
    log.set_file(&g_file_log);
    return true;
}

std::atomic<bool> g_stop{false};
Navigator* g_navigator = nullptr;

void on_trip(const char* task, void* /*ctx*/) noexcept {
    if (g_navigator != nullptr) {
        g_navigator->on_watchdog_trip(task);
    }
}

const char* state_name(std::uint8_t s) {
    static constexpr std::array<const char*, 5> kNames = {"idle", "driving", "arrived", "failed",
                                                          "cancelled"};
    return s < kNames.size() ? kNames.at(s) : "?";
}

airoxr::ZenohTransport g_transport;
PrintingLog g_log;

}  // namespace

int main(int argc, char** argv) {
    const char* locator = CONFIG_AIROXR_ZENOH_LOCATOR;
    if (const char* env = std::getenv("AIROXR_ZENOH_LOCATOR")) {
        locator = env;
    }
    if (argc > 1) {
        locator = argv[1];
    }
    std::signal(SIGINT, [](int) { g_stop = true; });
    std::signal(SIGTERM, [](int) { g_stop = true; });
    if (!open_file_log(g_log)) {
        return 1;
    }

    // Goals are actuations, which need no token; the broker still decides
    // (armed, inside the envelope) and logs every goal.
    airoxr::Broker broker(kNode, nullptr, g_log, &airoxr::pal::wall_ns);
    airoxr::TaskWatchdog watchdog(kNode, &g_log, &on_trip, nullptr);
    if (!g_transport.open(locator)) {
        std::printf("navigator: cannot connect to %s\n", locator);
        return 1;
    }
    airoxr::Node node(kNode, g_transport, &broker, &watchdog);
    static Navigator navigator(node, g_log);
    g_navigator = &navigator;
    static airoxr::pal::PeriodicTask loop;
    if (!node.announce() || !watchdog.start(10'000'000)) {
        std::printf("navigator: cannot start\n");
        return 1;
    }
    if (!navigator.start(&loop)) {
        std::printf("navigator: cannot start its topics or loop\n");
        return 1;
    }
    std::printf("navigator: ready on %s\n", locator);
    std::fflush(stdout);

    Navigator::Snapshot last{};
    while (!g_stop) {
        airoxr::pal::sleep_ns(50'000'000);
        const Navigator::Snapshot s = navigator.snapshot();
        if (s.state != last.state || std::strcmp(s.id.data(), last.id.data()) != 0) {
            std::printf("nav: %s %s %s\n", state_name(s.state), s.id.data(), s.reason.data());
            std::fflush(stdout);
            last = s;
        }
    }
    navigator.halt();
    loop.stop();
    watchdog.stop();
    std::printf("navigator: stopped\n");
    g_transport.close();
    return 0;
}
