// SPDX-License-Identifier: Apache-2.0
// Differential-drive base controller. See controller.hpp.
#include "controller.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/cdr.hpp"
#include "airoxr/msg_containers.hpp"
#include "arming.hpp"

namespace airoxr::base {

namespace {

constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::uint32_t kPublishEvery = 2;   // ticks: 25 Hz at 50 Hz
constexpr std::uint32_t kRefreshEvery = 25;  // ticks: resend PWM twice a second
constexpr std::uint32_t kStateEvery = 25;    // ticks: /base/state at 2 Hz
constexpr double kPi = 3.14159265358979323846;
constexpr double kStillRadS = 0.2;           // a wheel slower than this is "not moving"
constexpr double kStallMinTargetRadS = 1.0;  // only check wheels asked to turn this fast

void set_stamp(builtin_interfaces::msg::Time& t, std::int64_t wall) noexcept {
    t.sec = static_cast<std::int32_t>(wall / kNsPerSecond);
    t.nanosec = static_cast<std::uint32_t>(wall % kNsPerSecond);
}

const char* dev_name(std::size_t i) noexcept {
    static constexpr std::array<const char*, 7> kNames = {
        "left_fwd", "left_rev", "right_fwd", "right_rev", "left_enc", "right_enc", "imu",
    };
    return kNames.at(i);
}

}  // namespace

Controller::Controller(Node& node, ActionSink& log, hal::Registry& devices,
                       const Config& config) noexcept
    : node_(node), log_(log), devices_(devices), config_(config) {
    wheels_.at(0).name = "left_wheel";
    wheels_.at(1).name = "right_wheel";
}

Status<StartError> Controller::start(pal::PeriodicTask* loop) noexcept {
    // Entity check: every device must exist, be of the right kind, and be
    // ready. If one is not, drive nothing and log why.
    std::array<hal::PwmChannel*, 4> pwm{};
    std::array<hal::Encoder*, 2> enc{};
    for (std::size_t i = 0; i < 7; ++i) {
        hal::HalError error = hal::HalError::kNotFound;
        bool ok = false;
        if (i < 4) {
            auto r = devices_.find<hal::PwmChannel>(dev_name(i));
            ok = r.has_value();
            if (ok) {
                pwm.at(i) = r.value();
            } else {
                error = r.error();
            }
        } else if (i < 6) {
            auto r = devices_.find<hal::Encoder>(dev_name(i));
            ok = r.has_value();
            if (ok) {
                enc.at(i - 4) = r.value();
            } else {
                error = r.error();
            }
        } else {
            auto r = devices_.find<hal::Imu>(dev_name(i));
            ok = r.has_value();
            if (ok) {
                imu_ = r.value();
            } else {
                error = r.error();
            }
        }
        if (!ok) {
            std::array<char, 48> reason{};
            (void)std::snprintf(reason.data(), reason.size(), "%s:%s", hal::to_string(error),
                                dev_name(i));
            std::replace(reason.begin(), reason.end(), ' ', '-');  // "not-found:imu"
            log_event("base/start", config_.target, reason.data());
            return make_error(StartError::kMissingDevice);
        }
    }
    wheels_.at(0).fwd = pwm.at(0);
    wheels_.at(0).rev = pwm.at(1);
    wheels_.at(1).fwd = pwm.at(2);
    wheels_.at(1).rev = pwm.at(3);
    wheels_.at(0).enc = enc.at(0);
    wheels_.at(1).enc = enc.at(1);

    {
        const pal::LockGuard lock(mutex_);
        stop_locked(true);  // a known output before anything else
        for (Wheel& w : wheels_) {
            auto p = w.enc->position_rad();
            w.last_pos = p.has_value() ? p.value() : 0.0;
        }
    }

    // Joint names never change: fill them once.
    bool names_ok = true;
    for (const Wheel& w : wheels_) {
        names_ok = msg_resize(joints_.name, joints_.name.size() + 1) &&
                   msg_set(joints_.name[joints_.name.size() - 1], w.name) && names_ok;
    }
    names_ok = msg_set(joints_.header.frame_id, "base_link") && names_ok;
    names_ok = msg_resize(joints_.position, 2) && msg_resize(joints_.velocity, 2) && names_ok;
    if (!names_ok) {
        return make_error(StartError::kTopics);
    }

    auto imu_pub = node_.advertise<sensor_msgs::msg::Imu>("/imu");
    auto joints_pub = node_.advertise<sensor_msgs::msg::JointState>("/joint_states");
    auto odom_pub = node_.advertise<nav_msgs::msg::Odometry>("/odom");
    auto state_pub = node_.advertise<airoxr_msgs::msg::BaseState>("/base/state");
    if (!imu_pub || !joints_pub || !odom_pub || !state_pub) {
        return make_error(StartError::kTopics);
    }
    imu_pub_.emplace(imu_pub.value());
    joints_pub_.emplace(joints_pub.value());
    odom_pub_.emplace(odom_pub.value());
    state_pub_.emplace(state_pub.value());
    if (!node_.subscribe<geometry_msgs::msg::Twist>("/cmd_vel", &Controller::on_cmd_vel, this) ||
        !node_.subscribe<airoxr_msgs::msg::ArmRequest>("/base/arm", &Controller::on_arm, this)) {
        return make_error(StartError::kTopics);
    }
    if (config_.fault_injection &&
        !node_.subscribe<std_msgs::msg::String>("/base/fault", &Controller::on_fault, this)) {
        return make_error(StartError::kTopics);
    }
    last_tick_ns_ = pal::monotonic_ns();
    if (loop != nullptr &&
        !node_.every(*loop, "base/control", config_.period_ns, &Controller::run, this)) {
        return make_error(StartError::kLoop);
    }
    return Ok{};
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
void Controller::on_cmd_vel(const geometry_msgs::msg::Twist& msg, void* self) noexcept {
    static_cast<Controller*>(self)->handle_cmd(msg);
}

void Controller::on_arm(const airoxr_msgs::msg::ArmRequest& msg, void* self) noexcept {
    static_cast<Controller*>(self)->handle_arm(msg);
}

void Controller::on_fault(const std_msgs::msg::String& msg, void* self) noexcept {
    constexpr const char* kPrefix = "stall_ms=";
    const std::size_t n = std::strlen(kPrefix);
    if (msg.data.size() <= n || std::strncmp(msg.data.c_str(), kPrefix, n) != 0) {
        return;
    }
    const long ms = std::strtol(msg.data.c_str() + n, nullptr, 10);  // NOLINT
    if (ms > 0 && ms <= 10'000) {
        static_cast<Controller*>(self)->inject_stall(ms * 1'000'000LL);
    }
}

void Controller::handle_cmd(const geometry_msgs::msg::Twist& msg) noexcept {
    const double v = msg.linear.x;
    const double w = msg.angular.z;
    const double half = config_.track_m / 2.0;
    const double wheel_max =
        std::max(std::fabs(v - w * half), std::fabs(v + w * half)) / config_.wheel_radius_m;
    // Everything else in the Twist (linear.y, angular.x, ...) is ignored: a
    // differential drive cannot do it. NaN fails every comparison, so it is
    // outside the envelope.
    const bool inside = std::fabs(v) <= config_.max_linear_m_s &&
                        std::fabs(w) <= config_.max_angular_rad_s &&
                        wheel_max <= config_.wheel_max_rad_s;

    ActionRequest req;
    req.action = "base/drive";
    req.target = config_.target;
    req.action_class = ActionClass::kActuate;
    req.origin = Origin::kOperator;
    req.armed = armed();
    req.inside_envelope = inside;
    const Verdict verdict = node_.act(req);

    const pal::LockGuard lock(mutex_);
    if (verdict.decision == Decision::kAllow) {
        cmd_linear_ = v;
        cmd_angular_ = w;
        cmd_ns_ = pal::monotonic_ns();
        deadman_stopped_ = false;
        ++counters_.accepted;
    } else {
        // A refused command never moves the robot, and stops it if it was.
        cmd_linear_ = 0;
        cmd_angular_ = 0;
        ++counters_.refused;
        set_last_event("base/drive", to_string(verdict.reason));
        stop_locked(false);
    }
}

void Controller::handle_arm(const airoxr_msgs::msg::ArmRequest& msg) noexcept {
    if (msg.arm && !sensors_ready()) {
        log_event("base/arm", config_.target, "device-not-ready");
        return;
    }
    switch (apps::request_arm(node_, msg, config_.target, "base/arm", "base/disarm")) {
        case apps::ArmOutcome::kDisarmed: {
            const pal::LockGuard lock(mutex_);
            armed_ = false;
            stop_locked(false);
            break;
        }
        case apps::ArmOutcome::kArmed: {
            const pal::LockGuard lock(mutex_);
            armed_ = true;
            cmd_linear_ = 0;
            cmd_angular_ = 0;
            deadman_stopped_ = true;  // no motion until a command arrives
            break;
        }
        case apps::ArmOutcome::kBadToken:
            log_event("base/arm", config_.target, "bad-token:encode");
            break;
        case apps::ArmOutcome::kRefused:
            set_last_event("base/arm", "refused");  // the broker logged why
            break;
    }
}

// ---------------------------------------------------------------------------
// Control loop
// ---------------------------------------------------------------------------
void Controller::run(void* self) noexcept {
    static_cast<Controller*>(self)->tick();
}

void Controller::inject_stall(std::int64_t ns) noexcept {
    const pal::LockGuard lock(mutex_);
    stall_inject_ns_ = ns;
}

void Controller::tick() noexcept {
    std::int64_t stall = 0;
    {
        const pal::LockGuard lock(mutex_);
        stall = stall_inject_ns_;
        stall_inject_ns_ = 0;
    }
    if (stall > 0) {
        // Outside the lock, so the watchdog's trip can still stop the wheels.
        pal::sleep_ns(stall);
    }

    const std::int64_t now = pal::monotonic_ns();
    {
        const pal::LockGuard lock(mutex_);
        const double dt = static_cast<double>(now - last_tick_ns_) / kNsPerSecond;
        last_tick_ns_ = now;

        // Sensors first: a robot whose encoders have gone quiet is not driven.
        bool sensors_ok = true;
        std::array<double, 2> moved{};
        for (std::size_t i = 0; i < wheels_.size(); ++i) {
            Wheel& w = wheels_.at(i);
            const auto p = w.enc->position_rad();
            if (!p.has_value()) {
                sensors_ok = false;
                continue;
            }
            moved.at(i) = p.value() - w.last_pos;
            if (dt > 0) {
                w.speed = moved.at(i) / dt;
            }
            w.last_pos = p.value();
        }
        if (sensors_ok) {
            update_odom_locked(moved.at(0) * config_.wheel_radius_m,
                               moved.at(1) * config_.wheel_radius_m, dt);
        }
        if (!sensors_ok) {
            if (armed_) {
                armed_ = false;
                log_event("health/device", config_.target, "encoder-not-ready");
            }
            stop_locked(false);
            ++ticks_;
            return;
        }

        double v = 0;
        double omega = 0;
        if (armed_ && !deadman_stopped_) {
            if (now - cmd_ns_ > config_.deadman_ns) {
                deadman_stopped_ = true;
                ++counters_.deadman;
                log_event("health/deadman", config_.target, "no-command");
            } else {
                v = cmd_linear_;
                omega = cmd_angular_;
            }
        }
        const double half = config_.track_m / 2.0;
        const std::array<double, 2> target = {
            (v - omega * half) / config_.wheel_radius_m,
            (v + omega * half) / config_.wheel_radius_m,
        };
        const bool refresh = (ticks_ % kRefreshEvery) == 0;
        for (std::size_t i = 0; i < wheels_.size(); ++i) {
            Wheel& w = wheels_.at(i);
            const double t = target.at(i);
            double duty = 0;
            if (t != 0.0) {
                duty = t / config_.wheel_max_rad_s + config_.kp * (t - w.speed);
            }
            set_wheel_locked(w, duty, refresh);
            check_stall_locked(w, t, now);
        }
        ++ticks_;
    }
    if (ticks_ % kPublishEvery == 0) {
        publish_state(pal::wall_ns());
    }
    if (config_.odom_every != 0 && ticks_ % config_.odom_every == 0) {
        publish_odom(pal::wall_ns());
    }
    if (ticks_ % kStateEvery == 0) {
        publish_base_state(pal::wall_ns());
    }
}

void Controller::update_odom_locked(double d_left, double d_right, double dt) noexcept {
    // Heading from the gyro when there is a reading (wheels slip in turns),
    // otherwise from the wheels.
    double d_yaw = (d_right - d_left) / config_.track_m;
    if (imu_ != nullptr && dt > 0) {
        const auto r = imu_->read();
        if (r.has_value()) {
            d_yaw = r.value().gyro.at(2) * dt;
        }
    }
    const double ds = (d_left + d_right) / 2.0;
    const double mid = pose_.yaw + d_yaw / 2.0;
    pose_.x += ds * std::cos(mid);
    pose_.y += ds * std::sin(mid);
    pose_.yaw = std::remainder(pose_.yaw + d_yaw, 2.0 * kPi);
    if (dt > 0) {
        odom_v_ = ds / dt;
        odom_w_ = d_yaw / dt;
    }
}

void Controller::on_watchdog_trip(const char* /*task*/) noexcept {
    // TaskWatchdog has already logged health/watchdog with the task name.
    const pal::LockGuard lock(mutex_);
    armed_ = false;
    cmd_linear_ = 0;
    cmd_angular_ = 0;
    ++counters_.trips;
    set_last_event("health/watchdog", "trip");
    stop_locked(true);
}

void Controller::halt() noexcept {
    const pal::LockGuard lock(mutex_);
    armed_ = false;
    cmd_linear_ = 0;
    cmd_angular_ = 0;
    stop_locked(true);
}

// ---------------------------------------------------------------------------
// Outputs
// ---------------------------------------------------------------------------
void Controller::stop_locked(bool force) noexcept {
    for (Wheel& w : wheels_) {
        if (w.fwd != nullptr) {
            set_wheel_locked(w, 0.0, force);
        }
    }
}

void Controller::set_wheel_locked(Wheel& w, double duty, bool force) noexcept {
    duty = std::clamp(duty, -1.0, 1.0);
    w.duty = duty;
    const int fwd = static_cast<int>(std::lround(std::max(duty, 0.0) * 1000.0));
    const int rev = static_cast<int>(std::lround(std::max(-duty, 0.0) * 1000.0));
    // At most one input is non-zero. Write the one going to zero first, so
    // the bridge never sees both inputs on.
    const auto send = [&](hal::PwmChannel* ch, int value, int& last) {
        if ((force || value != last) &&
            ch->set_permille(config_.pwm_period_ns, static_cast<std::uint32_t>(value))) {
            last = value;
        }
    };
    if (fwd == 0) {
        send(w.fwd, fwd, w.fwd_permille);
        send(w.rev, rev, w.rev_permille);
    } else {
        send(w.rev, rev, w.rev_permille);
        send(w.fwd, fwd, w.fwd_permille);
    }
}

void Controller::check_stall_locked(Wheel& w, double target, std::int64_t now) noexcept {
    const bool asked = std::fabs(target) >= kStallMinTargetRadS;
    const bool moving = std::fabs(w.speed) >= kStillRadS;
    if (!asked || moving) {
        w.still_since_ns = 0;
        w.stall_reported = false;
        return;
    }
    if (w.still_since_ns == 0) {
        w.still_since_ns = now;
    } else if (!w.stall_reported && now - w.still_since_ns >= config_.stall_ns) {
        w.stall_reported = true;
        ++counters_.stalls;
        log_event("health/stall", w.name, "encoder-not-moving");
    }
}

void Controller::publish_state(std::int64_t wall) noexcept {
    if (joints_pub_) {
        set_stamp(joints_.header.stamp, wall);
        {
            const pal::LockGuard lock(mutex_);
            for (std::size_t i = 0; i < wheels_.size(); ++i) {
                joints_.position[i] = wheels_.at(i).last_pos;
                joints_.velocity[i] = wheels_.at(i).speed;
            }
        }
        (void)joints_pub_->publish(joints_);
    }
    if (imu_pub_ && imu_ != nullptr) {
        const auto r = imu_->read();
        if (!r.has_value()) {
            return;  // never publish a reading we do not have
        }
        sensor_msgs::msg::Imu m{};
        set_stamp(m.header.stamp, wall);
        (void)msg_set(m.header.frame_id, "base_link");
        m.orientation.w = 1.0;
        m.orientation_covariance.at(0) = -1.0;  // ROS: no orientation estimate
        m.angular_velocity.x = r.value().gyro.at(0);
        m.angular_velocity.y = r.value().gyro.at(1);
        m.angular_velocity.z = r.value().gyro.at(2);
        m.linear_acceleration.x = r.value().accel.at(0);
        m.linear_acceleration.y = r.value().accel.at(1);
        m.linear_acceleration.z = r.value().accel.at(2);
        (void)imu_pub_->publish(m);
    }
}

void Controller::publish_odom(std::int64_t wall) noexcept {
    if (!odom_pub_) {
        return;
    }
    nav_msgs::msg::Odometry m{};
    set_stamp(m.header.stamp, wall);
    bool ok = msg_set(m.header.frame_id, "odom");
    ok = msg_set(m.child_frame_id, "base_link") && ok;
    if (!ok) {
        return;
    }
    {
        const pal::LockGuard lock(mutex_);
        m.pose.pose.position.x = pose_.x;
        m.pose.pose.position.y = pose_.y;
        m.pose.pose.orientation.z = std::sin(pose_.yaw / 2.0);
        m.pose.pose.orientation.w = std::cos(pose_.yaw / 2.0);
        m.twist.twist.linear.x = odom_v_;
        m.twist.twist.angular.z = odom_w_;
    }
    // Rough, fixed uncertainties; z, roll and pitch are not estimated.
    constexpr std::array<std::size_t, 6> kDiag = {0, 7, 14, 21, 28, 35};
    constexpr std::array<double, 6> kPoseVar = {0.01, 0.01, 1e6, 1e6, 1e6, 0.03};
    constexpr std::array<double, 6> kTwistVar = {0.01, 1e6, 1e6, 1e6, 1e6, 0.03};
    for (std::size_t i = 0; i < kDiag.size(); ++i) {
        m.pose.covariance.at(kDiag.at(i)) = kPoseVar.at(i);
        m.twist.covariance.at(kDiag.at(i)) = kTwistVar.at(i);
    }
    (void)odom_pub_->publish(m);
}

void Controller::publish_base_state(std::int64_t wall) noexcept {
    if (!state_pub_) {
        return;
    }
    airoxr_msgs::msg::BaseState m{};
    set_stamp(m.stamp, wall);
    m.devices_ready = sensors_ready();
    m.max_linear = config_.max_linear_m_s;
    m.max_angular = config_.max_angular_rad_s;
    m.armed = armed();
    {
        const pal::LockGuard lock(event_mutex_);
        if (!msg_set(m.last_event, last_event_.data())) {
            return;
        }
    }
    (void)state_pub_->publish(m);
}

// ---------------------------------------------------------------------------
// State and logging
// ---------------------------------------------------------------------------
Controller::Pose2D Controller::odometry() const noexcept {
    const pal::LockGuard lock(mutex_);
    return pose_;
}

void Controller::set_last_event(const char* action, const char* reason) noexcept {
    const pal::LockGuard lock(event_mutex_);
    (void)std::snprintf(last_event_.data(), last_event_.size(), "%s:%s", action,  // NOLINT
                        reason);
}
bool Controller::sensors_ready() const noexcept {
    return wheels_.at(0).enc != nullptr && wheels_.at(0).enc->ready() &&
           wheels_.at(1).enc->ready() && imu_ != nullptr && imu_->ready();
}

bool Controller::armed() const noexcept {
    const pal::LockGuard lock(mutex_);
    return armed_;
}

double Controller::left_duty() const noexcept {
    const pal::LockGuard lock(mutex_);
    return wheels_.at(0).duty;
}

double Controller::right_duty() const noexcept {
    const pal::LockGuard lock(mutex_);
    return wheels_.at(1).duty;
}

Controller::Counters Controller::counters() const noexcept {
    const pal::LockGuard lock(mutex_);
    return counters_;
}

void Controller::log_event(const char* action, const char* target, const char* reason) noexcept {
    ActionRecord record{};
    set_stamp(record.stamp, pal::wall_ns());
    record.action_class = ActionRecord::CLASS_READ;
    record.origin = ActionRecord::ORIGIN_LOCAL;
    record.decision = ActionRecord::DECISION_DENY;
    const char* node = node_.name();
    const std::size_t n = std::min(std::strlen(node), kNodeNameMax);
    bool ok = msg_assign(record.node, node, n);
    ok = msg_set(record.action, action) && ok;
    ok = msg_set(record.target, target) && ok;
    ok = msg_assign(record.reason, reason, std::min<std::size_t>(std::strlen(reason), 48)) && ok;
    set_last_event(action, reason);
    if (ok) {
        (void)log_.append(record);
    }
}

}  // namespace airoxr::base
