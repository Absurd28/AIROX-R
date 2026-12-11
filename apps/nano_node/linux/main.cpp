// SPDX-License-Identifier: Apache-2.0
// nano_node on Linux: Nano Lite's node with an in-memory LED and the host's
// numbers for health. Built in every host preset with Zenoh; the nano-coop
// preset builds it without threads, as on the ESP8266. Used by
// tests/integration/nano_bus.sh and the CI ROS 2 check.
//
//   nano_node [LOCATOR]
//
// AIROXR_ZENOH_LOCATOR and AIROXR_OPERATOR_KEY (Ed25519 public key, 64 hex
// digits, key id 1) as for base_controller. Every action-log entry is printed
// as "log: <allow|confirm|deny> <action> <target> <reason>", and LED changes
// as "led: on|off".
#include <array>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/hal.hpp"
#include "airoxr/token.hpp"
#include "airoxr/watchdog.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "nano_node.hpp"

namespace {

using airoxr::ActionRecord;

constexpr const char* kNode = "nano_lite";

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

/// The LED of the host build: a bit in memory that reports its changes.
class MemoryLed final : public airoxr::hal::GpioPin {
  public:
    [[nodiscard]] bool ready() const noexcept override { return true; }
    airoxr::Status<airoxr::hal::HalError> configure(airoxr::hal::GpioMode) noexcept override {
        return airoxr::Ok{};
    }
    airoxr::Status<airoxr::hal::HalError> set(bool active) noexcept override {
        if (active != level_) {
            std::printf("led: %s\n", active ? "on" : "off");
            std::fflush(stdout);
        }
        level_ = active;
        return airoxr::Ok{};
    }
    airoxr::Result<bool, airoxr::hal::HalError> get() noexcept override { return level_; }

  private:
    bool level_ = false;
};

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

std::int64_t g_started_ns = 0;

void host_health(airoxr::nano::Health& h, void* /*ctx*/) noexcept {
    h.uptime_s =
        static_cast<std::uint32_t>((airoxr::pal::monotonic_ns() - g_started_ns) / 1'000'000'000LL);
    h.boots = 1;
    h.relay = "off";  // the host has no public relay
}

std::atomic<bool> g_stop{false};

airoxr::ZenohTransport g_transport;
PrintingLog g_log;
std::array<airoxr::TrustedKey, 1> g_keys{};
std::array<airoxr::NonceSlot, 16> g_nonces{};

}  // namespace

int main(int argc, char** argv) {
    g_started_ns = airoxr::pal::monotonic_ns();
    const char* locator = CONFIG_AIROXR_ZENOH_LOCATOR;
    if (const char* env = std::getenv("AIROXR_ZENOH_LOCATOR")) {
        locator = env;
    }
    if (argc > 1) {
        locator = argv[1];
    }
    std::signal(SIGINT, [](int) { g_stop = true; });
    std::signal(SIGTERM, [](int) { g_stop = true; });

    std::size_t key_count = 0;
    if (parse_key(std::getenv("AIROXR_OPERATOR_KEY"), g_keys.at(0))) {
        key_count = 1;
    } else {
        std::printf("nano_node: no operator key; the node cannot be armed\n");
    }
    airoxr::TokenVerifier verifier(airoxr::Span<const airoxr::TrustedKey>(g_keys.data(), key_count),
                                   airoxr::Span<airoxr::NonceSlot>(g_nonces));
    airoxr::Broker broker(kNode, &verifier, g_log, &airoxr::pal::wall_ns);
    airoxr::TaskWatchdog watchdog(kNode, &g_log, nullptr, nullptr);

    if (!g_transport.open(locator)) {
        std::printf("nano_node: cannot connect to %s\n", locator);
        return 1;
    }
    airoxr::Node node(kNode, g_transport, &broker, &watchdog);
    MemoryLed led;
    airoxr::hal::Registry devices;
    if (!devices.add("led", led)) {
        return 1;
    }
    airoxr::nano::Config config;
    config.hardware_id = "host";
    config.health = &host_health;
    static airoxr::nano::NanoNode nano(node, devices, g_log, config);
    static airoxr::pal::PeriodicTask diag;
    if (!node.announce() || !watchdog.start(100'000'000)) {
        std::printf("nano_node: cannot start\n");
        return 1;
    }
    if (!nano.start(&diag)) {
        std::printf("nano_node: refused to start (see the log line above)\n");
        return 1;
    }
    std::printf("nano_node: ready on %s\n", locator);
    std::fflush(stdout);

    while (!g_stop) {
        airoxr::pal::sleep_ns(100'000'000);
    }
    diag.stop();
    watchdog.stop();
    const auto c = nano.counters();
    std::printf("nano_node: stopped (%u published, %u led allowed, %u refused)\n", c.published,
                c.led_allowed, c.led_refused);
    g_transport.close();
    return 0;
}
