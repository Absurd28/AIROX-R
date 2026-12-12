// SPDX-License-Identifier: Apache-2.0
// Navigator. See navigator.hpp.
#include "navigator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/msg_containers.hpp"

namespace airoxr::nav {

namespace {

using airoxr_msgs::msg::NavGoal;
using airoxr_msgs::msg::NavStatus;

constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::uint32_t kStatusEvery = 4;  // ticks: 5 Hz at 20 Hz
constexpr double kPi = 3.14159265358979323846;

double wrap(double a) noexcept {
    return std::remainder(a, 2.0 * kPi);
}

double clamp_mag(double value, double lo, double hi) noexcept {
    const double mag = std::clamp(std::fabs(value), lo, hi);
    return value < 0 ? -mag : mag;
}

double yaw_of(const geometry_msgs::msg::Quaternion& q) noexcept {
    return std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
}

std::int64_t seconds_ns(double s) noexcept {
    return static_cast<std::int64_t>(s * static_cast<double>(kNsPerSecond));
}

template <typename S, std::size_t N>
void copy_text(std::array<char, N>& out, const S& in) noexcept {
    const std::size_t n = std::min(in.size(), N - 1);
    std::memcpy(out.data(), in.data(), n);
    out.at(n) = '\0';
}

void set_stamp(builtin_interfaces::msg::Time& t, std::int64_t wall) noexcept {
    t.sec = static_cast<std::int32_t>(wall / kNsPerSecond);
    t.nanosec = static_cast<std::uint32_t>(wall % kNsPerSecond);
}

}  // namespace

Navigator::Navigator(Node& node, ActionSink& log, const Config& config) noexcept
    : node_(node), log_(log), config_(config), state_(NavStatus::IDLE) {}

Status<StartError> Navigator::start(pal::PeriodicTask* loop) noexcept {
    auto cmd = node_.advertise<geometry_msgs::msg::Twist>("/cmd_vel");
    auto status = node_.advertise<NavStatus>("/nav/status");
    if (!cmd || !status) {
        return make_error(StartError::kTopics);
    }
    cmd_pub_.emplace(cmd.value());
    status_pub_.emplace(status.value());
    if (!node_.subscribe<NavGoal>("/nav/goal", &Navigator::on_goal, this) ||
        !node_.subscribe<std_msgs::msg::String>("/nav/cancel", &Navigator::on_cancel, this) ||
        !node_.subscribe<nav_msgs::msg::Odometry>("/odom", &Navigator::on_odom, this) ||
        !node_.subscribe<airoxr_msgs::msg::BaseState>("/base/state", &Navigator::on_state, this)) {
        return make_error(StartError::kTopics);
    }
    if (loop != nullptr &&
        !node_.every(*loop, "nav/control", config_.period_ns, &Navigator::run, this)) {
        return make_error(StartError::kLoop);
    }
    return Ok{};
}

// ---------------------------------------------------------------------------
// Inputs
// ---------------------------------------------------------------------------
void Navigator::on_goal(const NavGoal& msg, void* self) noexcept {
    static_cast<Navigator*>(self)->handle_goal(msg);
}

void Navigator::on_cancel(const std_msgs::msg::String& /*msg*/, void* self) noexcept {
    auto* n = static_cast<Navigator*>(self);
    {
        const pal::LockGuard lock(n->mutex_);
        if (n->state_ == NavStatus::DRIVING) {
            n->finish_locked(NavStatus::CANCELLED, "cancelled");
        }
    }
    n->publish_status();
}

void Navigator::on_odom(const nav_msgs::msg::Odometry& msg, void* self) noexcept {
    auto* n = static_cast<Navigator*>(self);
    const pal::LockGuard lock(n->mutex_);
    n->pose_.x = msg.pose.pose.position.x;
    n->pose_.y = msg.pose.pose.position.y;
    n->pose_.yaw = yaw_of(msg.pose.pose.orientation);
    n->odom_ns_ = n->config_.clock();
}

void Navigator::on_state(const airoxr_msgs::msg::BaseState& msg, void* self) noexcept {
    auto* n = static_cast<Navigator*>(self);
    const pal::LockGuard lock(n->mutex_);
    n->base_armed_ = msg.armed;
    n->max_linear_ = msg.max_linear;
    n->max_angular_ = msg.max_angular;
    n->state_ns_ = n->config_.clock();
}

bool Navigator::goal_inside_locked(const NavGoal& msg, double speed, double turn) const noexcept {
    // NaN fails every comparison below, so it is never inside.
    const bool speeds_ok = msg.speed >= 0.0 && speed > 0.0 && turn > 0.0 &&
                           msg.speed <= max_linear_ && speed <= max_linear_ && turn <= max_angular_;
    switch (msg.kind) {
        case NavGoal::GOTO:
            return speeds_ok && std::hypot(msg.x - pose_.x, msg.y - pose_.y) <= config_.max_goal_m;
        case NavGoal::MOVE:
            return speeds_ok && std::fabs(msg.distance) <= config_.max_goal_m;
        case NavGoal::TURN:
            return msg.speed >= 0.0 && msg.speed <= max_angular_ && turn > 0.0 &&
                   turn <= max_angular_ && std::fabs(msg.angle) <= 4.0 * kPi;
        default:
            return false;
    }
}

void Navigator::handle_goal(const NavGoal& msg) noexcept {
    {
        // A sender that heard no answer sends the same goal again. The goal with this id was
        // already decided (and may be running or finished): answer with its status, never start
        // it twice.
        const pal::LockGuard lock(mutex_);
        if (!msg.id.empty() && msg.id == goal_.id) {
            status_pending_ = true;
            return;
        }
    }
    const std::int64_t now = config_.clock();
    ActionRequest req;
    req.action = "nav/goal";
    req.action_class = ActionClass::kActuate;
    req.origin =
        msg.origin == ActionRecord::ORIGIN_ASSISTANT ? Origin::kAssistant : Origin::kOperator;
    std::array<char, 33> label{};
    copy_text(label, msg.label);
    req.target = label.at(0) != '\0' ? label.data() : "base";
    double speed = 0;
    double turn = 0;
    {
        const pal::LockGuard lock(mutex_);
        const bool fresh = odom_ns_ != 0 && state_ns_ != 0 &&
                           now - odom_ns_ <= config_.odom_stale_ns &&
                           now - state_ns_ <= config_.state_stale_ns;
        const double share = config_.envelope_share;
        speed = msg.speed > 0.0 ? std::min(msg.speed, share * max_linear_)
                                : std::min(config_.default_speed, share * max_linear_);
        turn = (msg.kind == NavGoal::TURN && msg.speed > 0.0)
                   ? std::min(msg.speed, share * max_angular_)
                   : std::min(config_.default_turn, share * max_angular_);
        req.armed = fresh && base_armed_;
        req.inside_envelope = fresh && goal_inside_locked(msg, speed, turn);
    }
    const Verdict verdict = node_.act(req);  // logs the decision
    {
        const pal::LockGuard lock(mutex_);
        if (state_ == NavStatus::DRIVING) {
            finish_locked(NavStatus::CANCELLED, "replaced");
        }
        goal_ = msg;
        speed_ = speed;
        turn_ = turn;
        start_ = pose_;
        turned_ = 0;
        last_yaw_ = pose_.yaw;
        if (verdict.decision != Decision::kAllow) {
            std::array<char, 49> why{};
            (void)std::snprintf(why.data(), why.size(), "refused:%s",  // NOLINT
                                to_string(verdict.reason));
            remaining_ = 0;
            finish_locked(NavStatus::FAILED, why.data());
        } else {
            state_ = NavStatus::DRIVING;
            reason_.at(0) = '\0';
            const Command c = command_locked();
            remaining_ = c.remaining;
            best_ = c.remaining;
            best_err_ = c.heading_err;
            best_ns_ = now;
            double expected = 0;
            if (goal_.kind == NavGoal::TURN) {
                expected = std::fabs(goal_.angle) / turn_;
            } else {
                expected = c.remaining / speed_ + (goal_.kind == NavGoal::GOTO ? kPi / turn_ : 0);
            }
            deadline_ns_ = now + 3 * seconds_ns(expected) + config_.timeout_slack_ns;
            status_pending_ = true;
        }
    }
    publish_status();
}

// ---------------------------------------------------------------------------
// Control loop
// ---------------------------------------------------------------------------
void Navigator::run(void* self) noexcept {
    static_cast<Navigator*>(self)->tick();
}

const char* Navigator::stop_reason_locked(std::int64_t now) const noexcept {
    if (odom_ns_ == 0 || now - odom_ns_ > config_.odom_stale_ns) {
        return "odom-stale";
    }
    if (state_ns_ == 0 || now - state_ns_ > config_.state_stale_ns) {
        return "base-state-stale";
    }
    if (!base_armed_) {
        return "base-disarmed";
    }
    if (now > deadline_ns_) {
        return "timeout";
    }
    return nullptr;
}

Navigator::Command Navigator::command_goto_locked() const noexcept {
    Command c;
    const double dx = goal_.x - pose_.x;
    const double dy = goal_.y - pose_.y;
    c.remaining = std::hypot(dx, dy);
    if (c.remaining <= config_.goal_tolerance_m) {
        c.arrived = true;
        return c;
    }
    const double err = wrap(std::atan2(dy, dx) - pose_.yaw);
    c.heading_err = std::fabs(err);
    c.w = std::clamp(config_.kp_heading * err, -turn_, turn_);
    if (c.remaining < config_.near_m) {
        // Close in: creep along the heading (backwards if it overshot).
        c.v = std::clamp(config_.kp_linear * c.remaining * std::cos(err), -speed_, speed_);
        c.w = std::fabs(std::cos(err)) > 0.5 ? c.w * 0.5 : 0.0;
        if (std::fabs(c.v) < config_.min_speed) {
            c.v = c.v < 0 ? -config_.min_speed : config_.min_speed;
        }
        return c;
    }
    if (std::fabs(err) > config_.heading_gate_rad) {
        c.w = clamp_mag(c.w, config_.min_turn, turn_);  // turn in place first
        return c;
    }
    c.v = std::clamp(config_.kp_linear * c.remaining, config_.min_speed, speed_) * std::cos(err);
    return c;
}

Navigator::Command Navigator::command_move_locked() const noexcept {
    Command c;
    const double along =
        (pose_.x - start_.x) * std::cos(start_.yaw) + (pose_.y - start_.y) * std::sin(start_.yaw);
    const double rem = goal_.distance - along;
    c.remaining = std::fabs(rem);
    if (c.remaining <= config_.goal_tolerance_m) {
        c.arrived = true;
        return c;
    }
    c.v = clamp_mag(config_.kp_linear * rem, config_.min_speed, speed_);
    c.w = std::clamp(config_.kp_heading * wrap(start_.yaw - pose_.yaw), -turn_, turn_);
    return c;
}

Navigator::Command Navigator::command_turn_locked() noexcept {
    Command c;
    turned_ += wrap(pose_.yaw - last_yaw_);
    last_yaw_ = pose_.yaw;
    const double rem = goal_.angle - turned_;
    c.remaining = std::fabs(rem);
    if (c.remaining <= config_.turn_tolerance_rad) {
        c.arrived = true;
        return c;
    }
    c.w = clamp_mag(config_.kp_heading * rem, config_.min_turn, turn_);
    return c;
}

Navigator::Command Navigator::command_locked() noexcept {
    switch (goal_.kind) {
        case NavGoal::GOTO:
            return command_goto_locked();
        case NavGoal::MOVE:
            return command_move_locked();
        default:
            return command_turn_locked();
    }
}

void Navigator::check_progress_locked(const Command& c, std::int64_t now) noexcept {
    // Turning toward a GOTO target is progress too, though the distance stays.
    const double step = goal_.kind == NavGoal::TURN ? config_.progress_rad : config_.progress_m;
    const bool closer = c.remaining < best_ - step;
    const bool facing =
        goal_.kind == NavGoal::GOTO && c.heading_err < best_err_ - config_.progress_rad;
    if (closer || facing) {
        best_ = std::min(best_, c.remaining);
        best_err_ = std::min(best_err_, c.heading_err);
        best_ns_ = now;
    } else if (now - best_ns_ > config_.progress_ns) {
        finish_locked(NavStatus::FAILED, "no-progress");
    }
}

void Navigator::tick() noexcept {
    const std::int64_t now = config_.clock();
    double v = 0;
    double w = 0;
    bool drive = false;
    bool stop = false;
    bool status = false;
    {
        const pal::LockGuard lock(mutex_);
        if (state_ == NavStatus::DRIVING) {
            if (const char* why = stop_reason_locked(now)) {
                finish_locked(NavStatus::FAILED, why);
            } else {
                const Command c = command_locked();
                remaining_ = c.remaining;
                if (c.arrived) {
                    finish_locked(NavStatus::ARRIVED, "");
                } else {
                    check_progress_locked(c, now);
                    if (state_ == NavStatus::DRIVING) {
                        v = c.v;
                        w = c.w;
                        drive = true;
                    }
                }
            }
        }
        stop = stop_pending_;
        stop_pending_ = false;
        ++ticks_;
        status = status_pending_ || ticks_ % kStatusEvery == 0;
    }
    if (drive) {
        send_cmd(v, w);
    } else if (stop) {
        send_cmd(0.0, 0.0);
    }
    if (status) {
        publish_status();
    }
}

void Navigator::finish_locked(State state, const char* reason) noexcept {
    const bool failed = state == NavStatus::FAILED;
    state_ = state;
    (void)std::snprintf(reason_.data(), reason_.size(), "%s", reason);  // NOLINT
    stop_pending_ = true;
    status_pending_ = true;
    if (failed && std::strncmp(reason, "refused:", 8) != 0) {
        // Refusals are logged by the broker; stops of a running goal here.
        std::array<char, 33> label{};
        copy_text(label, goal_.label);
        log_event("nav/goal", label.at(0) != '\0' ? label.data() : "base", reason);
    }
}

void Navigator::on_watchdog_trip(const char* /*task*/) noexcept {
    {
        const pal::LockGuard lock(mutex_);
        if (state_ == NavStatus::DRIVING) {
            finish_locked(NavStatus::FAILED, "watchdog");
        }
        stop_pending_ = false;
    }
    send_cmd(0.0, 0.0);
    publish_status();
}

void Navigator::halt() noexcept {
    {
        const pal::LockGuard lock(mutex_);
        if (state_ == NavStatus::DRIVING) {
            finish_locked(NavStatus::CANCELLED, "shutdown");
        }
        stop_pending_ = false;
    }
    send_cmd(0.0, 0.0);
    publish_status();
}

// ---------------------------------------------------------------------------
// Outputs
// ---------------------------------------------------------------------------
void Navigator::send_cmd(double v, double w) noexcept {
    if (!cmd_pub_) {
        return;
    }
    geometry_msgs::msg::Twist t{};
    t.linear.x = v;
    t.angular.z = w;
    (void)cmd_pub_->publish(t);
}

void Navigator::publish_status() noexcept {
    if (!status_pub_) {
        return;
    }
    NavStatus m{};
    set_stamp(m.stamp, pal::wall_ns());
    {
        const pal::LockGuard lock(mutex_);
        status_pending_ = false;
        m.state = state_;
        m.remaining = remaining_;
        if (!msg_assign(m.id, goal_.id.data(), goal_.id.size()) ||
            !msg_assign(m.label, goal_.label.data(), goal_.label.size()) ||
            !msg_set(m.reason, reason_.data())) {
            return;
        }
    }
    (void)status_pub_->publish(m);
}

Navigator::Snapshot Navigator::snapshot() const noexcept {
    const pal::LockGuard lock(mutex_);
    Snapshot s;
    s.state = state_;
    s.remaining = remaining_;
    copy_text(s.id, goal_.id);
    s.reason = reason_;
    return s;
}

void Navigator::log_event(const char* action, const char* target, const char* reason) noexcept {
    ActionRecord record{};
    set_stamp(record.stamp, pal::wall_ns());
    record.action_class = ActionRecord::CLASS_ACTUATE;
    record.origin = ActionRecord::ORIGIN_LOCAL;
    record.decision = ActionRecord::DECISION_DENY;
    const char* node = node_.name();
    bool ok = msg_assign(record.node, node, std::min(std::strlen(node), kNodeNameMax));
    ok = msg_set(record.action, action) && ok;
    ok = msg_assign(record.target, target, std::min<std::size_t>(std::strlen(target), 32)) && ok;
    ok = msg_assign(record.reason, reason, std::min<std::size_t>(std::strlen(reason), 48)) && ok;
    if (ok) {
        (void)log_.append(record);
    }
}

}  // namespace airoxr::nav
