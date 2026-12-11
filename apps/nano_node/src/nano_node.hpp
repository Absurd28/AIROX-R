// SPDX-License-Identifier: Apache-2.0
// nano_node: AIROX-R Nano Lite's node on the shared bus. The same source runs
// in the ESP8266 firmware (ports/esp8266) and in the host app (linux/), which
// the integration checks and CI use.
//
//   /diagnostics  diagnostic_msgs/DiagnosticArray out  health, once a second
//   /nano/arm     airoxr_msgs/ArmRequest          in   arming needs a signed token
//   /nano/led     std_msgs/Bool                   in   the LED, through the broker
//
// Safety and grounding:
//  - The LED is a HAL device found by name; a missing or not-ready device
//    stops start() with a logged refusal (nothing is driven).
//  - Every LED command goes to the permission broker as an actuate action;
//    it is refused (and logged) unless the node is armed.
//  - Arming is a configure action and needs a signed confirmation token.
//  - Read-back: after setting the LED, the pin is read again; /diagnostics
//    reports what was read, and a mismatch is logged as health/led.
#pragma once

#include <cstdint>
#include <optional>

#include "airoxr/action_log.hpp"
#include "airoxr/hal.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr_msgs/msg/arm_request.hpp"
#include "diagnostic_msgs/msg/diagnostic_array.hpp"
#include "std_msgs/msg/bool.hpp"

namespace airoxr::nano {

/// The board's health, filled by the platform once a second.
struct Health {
    std::uint32_t uptime_s = 0;
    std::uint32_t free_heap = 0;      ///< bytes
    std::uint32_t largest_block = 0;  ///< bytes, the largest free heap block
    std::uint32_t boots = 0;
    std::uint32_t requests = 0;  ///< web requests served
    std::uint32_t bus_reconnects = 0;
    const char* relay = "off";  ///< public relay: "up", "down" or "off"
};

using HealthFn = void (*)(Health& out, void* ctx) noexcept;

struct Config {
    const char* hardware_id = "host";
    const char* led_device = "led";  ///< the GpioPin's name in the registry
    std::int64_t period_ns = 1'000'000'000;
    /// Below this largest free block the status is WARN (bytes).
    std::uint32_t warn_block = 5000;
    HealthFn health = nullptr;
    void* health_ctx = nullptr;
};

enum class StartError : std::uint8_t {
    kNoLed,        ///< no such device (logged)
    kLedNotReady,  ///< the device is not ready (logged)
    kTopics,       ///< a publisher or subscription could not be made
    kTask,         ///< the periodic task could not be started
};

class NanoNode {
  public:
    struct Counters {
        std::uint32_t published = 0;
        std::uint32_t led_allowed = 0;
        std::uint32_t led_refused = 0;
        std::uint32_t readback_errors = 0;
    };

    /// node, devices and log must outlive this object.
    NanoNode(Node& node, const hal::Registry& devices, ActionSink& log,
             const Config& config) noexcept;

    /// Entity check, then topics, then the 1 Hz task (on task; nullptr: the
    /// caller calls publish_diagnostics() itself, as the unit tests do).
    Status<StartError> start(pal::PeriodicTask* task) noexcept;

    /// Build and send one /diagnostics message.
    void publish_diagnostics() noexcept;

    [[nodiscard]] bool armed() const noexcept { return armed_; }
    /// The LED as last read back: empty until something has been read.
    [[nodiscard]] std::optional<bool> led() const noexcept { return led_; }
    [[nodiscard]] Counters counters() const noexcept { return counters_; }
    /// The message publish_diagnostics() last built (for tests).
    [[nodiscard]] const diagnostic_msgs::msg::DiagnosticArray& last_diagnostics() const noexcept {
        return diag_;
    }

  private:
    static void on_arm(const airoxr_msgs::msg::ArmRequest& msg, void* self) noexcept;
    static void on_led(const std_msgs::msg::Bool& msg, void* self) noexcept;
    static void run(void* self) noexcept;
    void handle_led(bool on) noexcept;
    void read_back() noexcept;
    void log_event(const char* action, const char* target, const char* reason) noexcept;

    Node& node_;
    const hal::Registry& devices_;
    ActionSink& log_;
    Config config_;
    hal::GpioPin* led_pin_ = nullptr;
    std::optional<Publisher<diagnostic_msgs::msg::DiagnosticArray>> pub_;
    diagnostic_msgs::msg::DiagnosticArray diag_{};  // static size: built in place
    bool armed_ = false;
    std::optional<bool> led_;
    Counters counters_{};
};

}  // namespace airoxr::nano
