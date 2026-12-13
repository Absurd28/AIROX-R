// SPDX-License-Identifier: Apache-2.0
// base_controller: the differential-drive base (controller.hpp) on the
// simulator's devices (hal_sim), for Linux and for Zephyr.
//
// Linux:  base_controller [--fault-injection] [locator]
//         base_controller --version   (prints "base_controller <version>")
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
//
// Updates: this image's version is CONFIG_AIROXR_UPDATE_VERSION. A new image
// on its test start (image_confirm.hpp: under MCUboot, or started by
// apps/update_agent) confirms itself only after a self-test: the router was
// reached, every device is ready, the node is announced and the control loop
// (which publishes /base/state) is running. Otherwise it stops unconfirmed and
// is reverted. CONFIG_AIROXR_UPDATE_SELFTEST_FAIL makes the self-test fail (a
// deliberately bad image for the checks).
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
#include "image_confirm.hpp"

#ifdef __ZEPHYR__
#include "time_sync.hpp"
#ifdef CONFIG_AIROXR_BASE_UPDATES
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>

#include "mcuboot_slot.hpp"
#include "updater.hpp"
#endif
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

#ifdef CONFIG_AIROXR_BASE_UPDATES
[[noreturn]] void restart(const char* why) {
    std::printf("base_controller: restarting (%s)\n", why);
    // Let the console and the last /update/status go out. (The checks
    // power-cycle the emulated board in this window: tests/integration/lib.sh.)
    k_sleep(K_SECONDS(2));
    sys_reboot(SYS_REBOOT_COLD);
}

/// Reach the router, trying for about a minute. After a restart the router
/// may still hold the link's previous session (see apps/update_node).
bool open_transport(airoxr::ZenohTransport& transport, const char* locator) {
    for (int attempt = 1; attempt <= 12; ++attempt) {
        if (transport.open(locator)) {
            if (attempt > 1) {
                std::printf("base_controller: router reached on attempt %d\n", attempt);
            }
            return true;
        }
        k_sleep(K_SECONDS(5));
    }
    return false;
}

airoxr::apps::McubootSlot g_slot;
#endif

/// A start that cannot finish. An image on its test start is not confirmed:
/// under MCUboot it restarts, so MCUboot puts the previous image back.
int start_failed() {
#ifdef CONFIG_AIROXR_BASE_UPDATES
    if (airoxr::apps::image_is_test()) {
        restart("not confirming this image; MCUboot reverts it");
    }
#endif
    return 1;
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
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("base_controller %s\n", CONFIG_AIROXR_UPDATE_VERSION);
            return 0;
        }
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

#ifdef CONFIG_AIROXR_BASE_UPDATES
    std::printf("base_controller: version %s, %s\n", CONFIG_AIROXR_UPDATE_VERSION,
                airoxr::apps::image_is_test() ? "not confirmed (test boot)" : "confirmed");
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

#ifdef CONFIG_AIROXR_BASE_UPDATES
    const bool connected = open_transport(g_transport, locator);
#else
    const bool connected = g_transport.open(locator).has_value();
#endif
    if (!connected) {
        std::printf("base_controller: cannot connect to %s\n", locator);
        return start_failed();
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
        return start_failed();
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
        return start_failed();
    }
    const bool testing = airoxr::apps::image_is_test();
#ifdef CONFIG_AIROXR_BASE_UPDATES
    // Before the control loop starts, so the topics are set up from one thread.
    airoxr::update::Config update_config;
    update_config.version = CONFIG_AIROXR_UPDATE_VERSION;
    update_config.confirmed = !testing;
    static airoxr::update::Updater updater(node, g_slot, g_log, update_config);
    const bool updates_ready = g_slot.init() && updater.start();
#endif
    const auto started = controller.start(&loop);
    if (!started) {
        std::printf("base_controller: refused to start (see the log line above)\n");
        return start_failed();
    }
    // The self-test passed this far: the router, the devices, the node and the loop.
    const char* failed = nullptr;
#ifdef CONFIG_AIROXR_BASE_UPDATES
    if (!updates_ready) {
        failed = "no update slot or topics";
    }
#endif
#ifdef CONFIG_AIROXR_UPDATE_SELFTEST_FAIL
    failed = "CONFIG_AIROXR_UPDATE_SELFTEST_FAIL";
#endif
    if (failed == nullptr && testing && !airoxr::apps::image_confirm()) {
        failed = "cannot confirm this image";
    }
    if (failed != nullptr) {
        std::printf("base_controller: self-test failed: %s%s\n", failed,
                    testing ? "; not confirming this image, so it is reverted" : "");
        std::fflush(stdout);
        controller.halt();
        loop.stop();
        watchdog.stop();
#ifdef CONFIG_AIROXR_BASE_UPDATES
        if (testing) {
            restart("not confirming this image; MCUboot reverts it");
        }
#endif
        g_transport.close();
        return 1;
    }
    if (testing) {
        std::printf("base_controller: self-test passed, image confirmed\n");
    }
#ifdef CONFIG_AIROXR_BASE_UPDATES
    updater.set_confirmed(true);
    updater.poll(true);  // the first /update/status
#endif
    std::printf("base_controller: ready on %s, robot %s, version %s%s\n", locator, kRobot,
                CONFIG_AIROXR_UPDATE_VERSION, fault_injection ? ", fault injection on" : "");
    std::fflush(stdout);

#ifdef CONFIG_AIROXR_BASE_UPDATES
    // Update work (flash writes) runs below Core's tasks, never delaying the
    // control loop, and one above zenoh-pico's threads, whose serial read
    // busy-polls at the lowest priority (decision 7) and would starve it there.
    k_thread_priority_set(k_current_get(), K_LOWEST_APPLICATION_THREAD_PRIO - 1);
    std::int64_t next_status = 0;
    while (!g_stop) {
        const std::int64_t now = airoxr::pal::monotonic_ns();
        const bool force = now >= next_status;
        if (force) {
            next_status = now + 1'000'000'000;
        }
        updater.poll(force);
        if (updater.reboot_requested()) {
            controller.halt();
            restart("new image written and verified; MCUboot tests it next");
        }
        k_sleep(K_MSEC(5));
    }
#else
    while (!g_stop) {
        airoxr::pal::sleep_ns(100'000'000);
    }
#endif
    controller.halt();
    loop.stop();
    watchdog.stop();
    const auto c = controller.counters();
    std::printf("base_controller: stopped (%u accepted, %u refused, %u deadman, %u trips)\n",
                c.accepted, c.refused, c.deadman, c.trips);
    g_transport.close();
    return 0;
}
