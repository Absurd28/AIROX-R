// SPDX-License-Identifier: Apache-2.0
#include "nano_node.hpp"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/msg_containers.hpp"
#include "arming.hpp"

namespace airoxr::nano {

namespace {

constexpr std::int64_t kNsPerSecond = 1000000000LL;

template <typename S>
bool set_value(S& s, std::uint32_t v) {
    char text[12];
    const int n = std::snprintf(text, sizeof(text), "%" PRIu32, v);
    return n > 0 && msg_assign(s, text, static_cast<std::size_t>(n));
}

}  // namespace

NanoNode::NanoNode(Node& node, const hal::Registry& devices, ActionSink& log,
                   const Config& config) noexcept
    : node_(node), devices_(devices), log_(log), config_(config) {}

Status<StartError> NanoNode::start(pal::PeriodicTask* task) noexcept {
    // Entity check: the LED must exist and be ready before anything is driven.
    // The registry checks the name, the kind and readiness.
    const auto pin = devices_.find<hal::GpioPin>(config_.led_device);
    if (!pin) {
        std::array<char, 48> reason{};  // "not-found:led", "not-ready:led", ...
        (void)std::snprintf(reason.data(), reason.size(), "%s:%s", hal::to_string(pin.error()),
                            config_.led_device);
        std::replace(reason.begin(), reason.end(), ' ', '-');
        log_event("nano/start", "led", reason.data());
        return make_error(pin.error() == hal::HalError::kNotReady ? StartError::kLedNotReady
                                                                  : StartError::kNoLed);
    }
    led_pin_ = pin.value();
    if (!led_pin_->configure(hal::GpioMode::kOutput)) {
        log_event("nano/start", "led", "not-ready:led");
        led_pin_ = nullptr;
        return make_error(StartError::kLedNotReady);
    }
    // Start dark, and know it.
    (void)led_pin_->set(false);
    read_back();

    auto pub = node_.advertise<diagnostic_msgs::msg::DiagnosticArray>("/diagnostics");
    if (!pub) {
        return make_error(StartError::kTopics);
    }
    pub_.emplace(pub.value());
    if (!node_.subscribe<airoxr_msgs::msg::ArmRequest>("/nano/arm", &NanoNode::on_arm, this) ||
        !node_.subscribe<std_msgs::msg::Bool>("/nano/led", &NanoNode::on_led, this)) {
        return make_error(StartError::kTopics);
    }
    if (task != nullptr &&
        !node_.every(*task, "nano/diag", config_.period_ns, &NanoNode::run, this)) {
        return make_error(StartError::kTask);
    }
    return Ok{};
}

void NanoNode::on_arm(const airoxr_msgs::msg::ArmRequest& msg, void* self) noexcept {
    auto* n = static_cast<NanoNode*>(self);
    switch (apps::request_arm(n->node_, msg, "nano", "nano/arm", "nano/disarm")) {
        case apps::ArmOutcome::kArmed:
            n->armed_ = true;
            break;
        case apps::ArmOutcome::kDisarmed:
            n->armed_ = false;
            break;
        case apps::ArmOutcome::kBadToken:
            n->log_event("nano/arm", "nano", "bad-token:encode");
            break;
        case apps::ArmOutcome::kRefused:
            break;  // the broker logged it
    }
}

void NanoNode::on_led(const std_msgs::msg::Bool& msg, void* self) noexcept {
    static_cast<NanoNode*>(self)->handle_led(msg.data);
}

void NanoNode::handle_led(bool on) noexcept {
    ActionRequest req;
    req.action = on ? "nano/led-on" : "nano/led-off";
    req.target = "led";
    req.action_class = ActionClass::kActuate;
    req.origin = Origin::kOperator;
    req.armed = armed_;
    req.inside_envelope = true;  // on and off are the only states
    if (node_.act(req).decision != Decision::kAllow || led_pin_ == nullptr) {
        ++counters_.led_refused;
        return;
    }
    ++counters_.led_allowed;
    if (!led_pin_->set(on)) {
        log_event("health/led", "led", "set-failed");
        ++counters_.readback_errors;
        led_.reset();
        return;
    }
    read_back();
    if (!led_ || *led_ != on) {
        log_event("health/led", "led", "readback-mismatch");
        ++counters_.readback_errors;
    }
}

void NanoNode::read_back() noexcept {
    const auto level = led_pin_->get();
    if (level) {
        led_ = level.value();
    } else {
        led_.reset();
    }
}

void NanoNode::run(void* self) noexcept {
    static_cast<NanoNode*>(self)->publish_diagnostics();
}

void NanoNode::publish_diagnostics() noexcept {
    Health h;
    if (config_.health != nullptr) {
        config_.health(h, config_.health_ctx);
    }
    const std::int64_t wall = pal::wall_ns();
    diag_.header.stamp.sec = static_cast<std::int32_t>(wall / kNsPerSecond);
    diag_.header.stamp.nanosec = static_cast<std::uint32_t>(wall % kNsPerSecond);
    bool ok = msg_resize(diag_.status, 1);
    if (!ok) {
        return;
    }
    auto& s = diag_.status[0];
    const bool low = config_.health != nullptr && h.largest_block < config_.warn_block;
    s.level = low ? diagnostic_msgs::msg::DiagnosticStatus::WARN
                  : diagnostic_msgs::msg::DiagnosticStatus::OK;
    ok = msg_set(s.name, "nano_lite: health") && ok;
    ok = msg_set(s.message, low ? "low memory" : "running") && ok;
    ok = msg_set(s.hardware_id, config_.hardware_id) && ok;

    struct Pair {
        const char* key;
        const char* text;      // a text value, or nullptr for number
        std::uint32_t number;  // used when text is nullptr
    };
    const char* led_text = !led_ ? "unknown" : (*led_ ? "on" : "off");
    const Pair pairs[] = {
        {"uptime_s", nullptr, h.uptime_s},
        {"free_heap", nullptr, h.free_heap},
        {"largest_block", nullptr, h.largest_block},
        {"boots", nullptr, h.boots},
        {"requests", nullptr, h.requests},
        {"relay", h.relay, 0},
        {"bus_reconnects", nullptr, h.bus_reconnects},
        {"armed", armed_ ? "yes" : "no", 0},
        {"led", led_text, 0},
    };
    ok = msg_resize(s.values, sizeof(pairs) / sizeof(pairs[0])) && ok;
    for (std::size_t i = 0; ok && i < s.values.size(); ++i) {
        const Pair& p = pairs[i];
        ok = msg_set(s.values[i].key, p.key) && ok;
        ok = (p.text != nullptr ? msg_set(s.values[i].value, p.text)
                                : set_value(s.values[i].value, p.number)) &&
             ok;
    }
    if (ok && pub_ && pub_->publish(diag_)) {
        ++counters_.published;
    }
}

void NanoNode::log_event(const char* action, const char* target, const char* reason) noexcept {
    ActionRecord record{};
    const std::int64_t wall = pal::wall_ns();
    record.stamp.sec = static_cast<std::int32_t>(wall / kNsPerSecond);
    record.stamp.nanosec = static_cast<std::uint32_t>(wall % kNsPerSecond);
    record.action_class = ActionRecord::CLASS_READ;
    record.origin = ActionRecord::ORIGIN_LOCAL;
    record.decision = ActionRecord::DECISION_DENY;
    const char* node = node_.name();
    bool ok = msg_assign(record.node, node, std::min(std::strlen(node), kNodeNameMax));
    ok = msg_set(record.action, action) && ok;
    ok = msg_set(record.target, target) && ok;
    ok = msg_set(record.reason, reason) && ok;
    if (ok) {
        (void)log_.append(record);
    }
}

}  // namespace airoxr::nano
