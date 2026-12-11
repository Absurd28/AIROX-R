// SPDX-License-Identifier: Apache-2.0
// Nano Lite on the AIROX-R bus: AIROX-R Core (cooperative PAL, zenoh-pico
// single-threaded over WiFiClient) running apps/nano_node, the same node the
// host build tests. See ports/esp8266/README.md, "On the bus".
//
//   /diagnostics  out  health once a second (diagnostic_msgs/DiagnosticArray)
//   /nano/arm     in   arming, with a token signed by the operator's key
//   /nano/led     in   the board LED (GPIO16), through the permission broker
//
// The bus task runs on every loop pass. It waits for Wi-Fi and the clock
// (tokens expire, so the board needs the time), opens the Zenoh session to the
// router set with the shell's "bus" command, then services Core's periodic
// tasks (zenoh-pico's read and lease, /diagnostics, the task watchdog). After
// the first open, zenoh-pico reconnects by itself if the router goes away.
//
// Only in the bus build (scripts/build.sh --bus, which defines AIROXR_NANO_BUS):
// with the relay as well, the ESP8266 has not the RAM (decision 0006).
#ifdef AIROXR_NANO_BUS
#include <ESP8266WiFi.h>
#include <cont.h>
#include <sys/time.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>

// clang-format off
#include <airoxr_core.h>  // first: lets arduino-cli find the Core library
// clang-format on
#include "airoxr/action_log.hpp"
#include "airoxr/broker.hpp"
#include "airoxr/hal.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/token.hpp"
#include "airoxr/watchdog.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "nano_node.hpp"
#include "os.h"

// ---- Core's cooperative PAL, ESP8266 port -------------------------------------------
namespace airoxr::pal {

std::int64_t monotonic_ns() noexcept {
    return static_cast<std::int64_t>(micros64()) * 1000LL;
}

std::int64_t wall_ns() noexcept {
    timeval tv{};
    gettimeofday(&tv, nullptr);
    return static_cast<std::int64_t>(tv.tv_sec) * 1000000000LL +
           static_cast<std::int64_t>(tv.tv_usec) * 1000LL;
}

bool set_wall_ns(std::int64_t /*now_ns*/) noexcept {
    return false;  // SNTP sets the clock
}

bool random_bytes(std::uint8_t* out, std::size_t len) noexcept {
    ESP.random(out, len);  // the hardware random number generator
    return true;
}

namespace port {
void idle_ns(std::int64_t ns) noexcept {
    // Only pal::sleep_ns() idles, and the firmware never calls it; yield
    // rather than block if something does.
    if (ns > 0) {
        delay(static_cast<unsigned long>(ns / 1000000LL));
    }
}
}  // namespace port

}  // namespace airoxr::pal

namespace os {

namespace {

// GPIO2: the ESP-12 module's blue LED, lit when low, the one LED every NodeMCU-style
// board has (many CH340 boards have none on GPIO16). The bus build gives it to
// /nano/led, so it has no heartbeat blink.
constexpr int kLedPin = 2;
constexpr time_t kSaneTime = 1735689600;  // 2025-01-01
constexpr uint32_t kBackoffMinMs = 5000;
constexpr uint32_t kBackoffMaxMs = 60000;

/// The LED, through the Arduino core's GPIO functions. Reads back the pin.
class ArduinoLed final : public airoxr::hal::GpioPin {
  public:
    ArduinoLed(int pin, bool active_low) noexcept : pin_(pin), active_low_(active_low) {}
    [[nodiscard]] bool ready() const noexcept override { return true; }
    airoxr::Status<airoxr::hal::HalError> configure(airoxr::hal::GpioMode mode) noexcept override {
        if (mode == airoxr::hal::GpioMode::kOutput) {
            digitalWrite(pin_, active_low_ ? HIGH : LOW);  // off before it drives
            pinMode(pin_, OUTPUT);
        } else {
            pinMode(pin_, INPUT);
        }
        return airoxr::Ok{};
    }
    airoxr::Status<airoxr::hal::HalError> set(bool active) noexcept override {
        digitalWrite(pin_, (active != active_low_) ? HIGH : LOW);
        return airoxr::Ok{};
    }
    airoxr::Result<bool, airoxr::hal::HalError> get() noexcept override {
        return (digitalRead(pin_) == HIGH) != active_low_;
    }

  private:
    int pin_;
    bool active_low_;
};

/// Keeps the last entries and prints each one in the OS log.
class BusLog final : public airoxr::ActionSink {
  public:
    airoxr::Result<std::uint64_t, airoxr::LogError> append(
        const airoxr::ActionRecord& r) noexcept override {
        static const char* const kDecision[] = {"allow", "confirm", "deny"};
        logf("bus: %s %.*s %.*s %.*s", r.decision < 3 ? kDecision[r.decision] : "?",
             static_cast<int>(r.action.size()), r.action.data(), static_cast<int>(r.target.size()),
             r.target.data(), static_cast<int>(r.reason.size()), r.reason.data());
        return log_.append(r);
    }

  private:
    airoxr::ActionLog<CONFIG_AIROXR_ACTION_LOG_ENTRIES> log_;
};

enum class St : uint8_t { kOff, kWaitWifi, kWaitTime, kBackoff, kConnected, kFailed };
const char* const kStName[] = {"off",     "waiting for Wi-Fi", "waiting for the clock",
                               "backoff", "connected",         "failed"};

void watchdog_trip(const char* task, void*) noexcept {
    logf("bus: watchdog: task %s missed its deadline", task);
}

/// Everything the bus needs. Allocated once, when a router is configured, so
/// a board with the bus off keeps that RAM (about 7 KB) for the relay.
struct Bus {
    explicit Bus(bool have_key) noexcept
        : verifier(airoxr::Span<const airoxr::TrustedKey>(keys.data(), have_key ? 1 : 0),
                   airoxr::Span<airoxr::NonceSlot>(nonces)),
          broker("nano_lite", &verifier, log, &airoxr::pal::wall_ns),
          watchdog("nano_lite", &log, &watchdog_trip, nullptr),
          node("nano_lite", transport, &broker, &watchdog),
          nano(node, devices, log, nano_config()) {}

    static const airoxr::nano::Config& nano_config() noexcept;

    airoxr::ZenohTransport transport;
    BusLog log;
    std::array<airoxr::TrustedKey, 1> keys{};
    std::array<airoxr::NonceSlot, 8> nonces{};
    airoxr::TokenVerifier verifier;
    airoxr::Broker broker;
    airoxr::TaskWatchdog watchdog;
    airoxr::Node node;
    airoxr::hal::Registry devices;
    airoxr::nano::NanoNode nano;
    airoxr::pal::PeriodicTask diag_task;
};

ArduinoLed g_led{kLedPin, true};
Bus* g_bus = nullptr;

St g_st = St::kOff;
bool g_ntp_started = false;
bool g_started = false;  // the node is up (only once per boot)
uint32_t g_next_ms = 0;
uint32_t g_backoff_ms = kBackoffMinMs;
uint32_t g_opens = 0;
uint32_t g_open_failures = 0;
char g_hw_id[24] = {};

void health(airoxr::nano::Health& h, void*) noexcept {
    const Stats& s = stats();
    h.uptime_s = millis() / 1000UL;
    h.free_heap = ESP.getFreeHeap();
    h.largest_block = ESP.getMaxFreeBlockSize();
    h.boots = boot_info().boots;
    h.requests = s.lan_requests + s.relay_requests;
    h.bus_reconnects = g_open_failures;
    h.relay = "off";  // the bus build has no relay
}

const airoxr::nano::Config& Bus::nano_config() noexcept {
    static airoxr::nano::Config cfg;
    snprintf(g_hw_id, sizeof g_hw_id, "esp8266-%08x", ESP.getChipId());
    cfg.hardware_id = g_hw_id;
    cfg.led_device = "led";
    cfg.health = &health;
    return cfg;
}

/// Allocate the bus objects with the operator's key, once per boot.
bool make_bus() {
    if (g_bus != nullptr) {
        return true;
    }
    const BusConfig& b = bus_config();
    g_bus = new (std::nothrow) Bus(b.key_valid != 0);
    if (g_bus == nullptr) {
        logf("bus: not enough memory (%lu bytes free)",
             static_cast<unsigned long>(ESP.getFreeHeap()));
        return false;
    }
    if (b.key_valid != 0) {
        std::memcpy(g_bus->keys[0].public_key.data(), b.operator_key, sizeof b.operator_key);
        g_bus->keys[0].id = 1;
    }
    logf("bus: %u bytes allocated (free heap %lu, largest block %lu)",
         static_cast<unsigned>(sizeof(Bus)), static_cast<unsigned long>(ESP.getFreeHeap()),
         static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    return true;
}

/// The node: entity check, topics and the 1 Hz task. Once per boot.
bool start_node() {
    Bus& bus = *g_bus;
    if (!bus.devices.add("led", g_led)) {
        logf("bus: cannot register the LED");
        return false;
    }
    if (!bus.node.announce() || !bus.watchdog.start(1000000000LL)) {
        logf("bus: cannot announce the node");
        return false;
    }
    if (!bus.nano.start(&bus.diag_task)) {
        logf("bus: nano_lite refused to start (see the log line above)");
        return false;
    }
    return true;
}

}  // namespace

const char* bus_state() {
    return kStName[static_cast<int>(g_st)];
}

uint32_t bus_published() {
    return g_bus != nullptr ? g_bus->nano.counters().published : 0;
}

void bus_print_status(Print& out) {
    const BusConfig& b = bus_config();
    out.printf(
        "bus        %s\nrouter     %s\noperator   %s\nopens      %lu (failed %lu)\n"
        "memory     free heap %lu, largest block %lu, loop stack never used %lu of %u\n",
        bus_state(), b.locator[0] != '\0' ? b.locator : "(off)",
        b.key_valid != 0 ? "key set" : "(no key: the node cannot be armed)",
        static_cast<unsigned long>(g_opens), static_cast<unsigned long>(g_open_failures),
        static_cast<unsigned long>(ESP.getFreeHeap()),
        static_cast<unsigned long>(ESP.getMaxFreeBlockSize()),
        static_cast<unsigned long>(ESP.getFreeContStack()), static_cast<unsigned>(CONT_STACKSIZE));
    if (g_bus != nullptr && g_started) {
        const airoxr::nano::NanoNode& n = g_bus->nano;
        const auto c = n.counters();
        const auto led = n.led();
        out.printf(
            "node       nano_lite, %s, LED %s\npublished  %lu  led allowed %lu  refused %lu  "
            "read-back errors %lu\n",
            n.armed() ? "armed" : "disarmed", !led ? "unknown" : (*led ? "on" : "off"),
            static_cast<unsigned long>(c.published), static_cast<unsigned long>(c.led_allowed),
            static_cast<unsigned long>(c.led_refused),
            static_cast<unsigned long>(c.readback_errors));
    }
}

void bus_task(void*) {
    const uint32_t now = millis();
    if (g_st == St::kConnected) {
        airoxr::pal::run_due();  // zenoh-pico's read and lease, /diagnostics, the watchdog
        return;
    }
    if (g_st == St::kFailed) {
        return;
    }
    if (bus_config().locator[0] == '\0' || in_setup_mode()) {
        g_st = St::kOff;
        return;
    }
    switch (g_st) {
        case St::kOff:
            if (!make_bus()) {
                g_st = St::kFailed;
                break;
            }
            g_st = St::kWaitWifi;
            break;
        case St::kWaitWifi:
            if (wifi_connected()) {
                g_st = St::kWaitTime;
            }
            break;
        case St::kWaitTime:
            if (time(nullptr) > kSaneTime) {
                g_next_ms = now;
                g_st = St::kBackoff;
            } else if (!g_ntp_started) {
                configTime(0, 0, "time.cloudflare.com", "pool.ntp.org");
                g_ntp_started = true;
            }
            break;
        case St::kBackoff:
            if (static_cast<int32_t>(now - g_next_ms) < 0) {
                break;
            }
            if (!wifi_connected()) {
                g_st = St::kWaitWifi;
                break;
            }
            ++g_opens;
            if (!g_bus->transport.open(bus_config().locator)) {
                ++g_open_failures;
                logf("bus: cannot open a session to %s; retry in %lu s", bus_config().locator,
                     static_cast<unsigned long>(g_backoff_ms / 1000));
                g_next_ms = now + g_backoff_ms;
                g_backoff_ms = std::min(g_backoff_ms * 2, kBackoffMaxMs);
                break;
            }
            g_backoff_ms = kBackoffMinMs;
            logf("bus: session open (free heap %lu, largest block %lu)",
                 static_cast<unsigned long>(ESP.getFreeHeap()),
                 static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
            if (!g_started) {
                if (!start_node()) {
                    g_bus->transport.close();
                    g_st = St::kFailed;
                    break;
                }
                g_started = true;
            }
            logf(
                "bus: connected to %s as nano_lite (free heap %lu, largest block %lu, "
                "loop stack never used %lu)",
                bus_config().locator, static_cast<unsigned long>(ESP.getFreeHeap()),
                static_cast<unsigned long>(ESP.getMaxFreeBlockSize()),
                static_cast<unsigned long>(ESP.getFreeContStack()));
            g_st = St::kConnected;
            break;
        default:
            break;
    }
}

}  // namespace os

#else  // the web build: no bus

#include "os.h"

namespace os {
const char* bus_state() {
    return "not in this build";
}
uint32_t bus_published() {
    return 0;
}
void bus_print_status(Print& out) {
    out.println(F("bus: not in this build (the bus build is scripts/build.sh --bus)"));
}
void bus_task(void*) {}
}  // namespace os

#endif  // AIROXR_NANO_BUS
