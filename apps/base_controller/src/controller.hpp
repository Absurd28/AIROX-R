// SPDX-License-Identifier: Apache-2.0
// Differential-drive base controller: the motor and sensor node of a wheeled
// robot, written against Core only, so the same code runs on Linux and on
// Zephyr, with real devices or the simulator's (hal_sim).
//
//   /cmd_vel      geometry_msgs/Twist   in   linear.x (m/s), angular.z (rad/s)
//   /base/arm     airoxr_msgs/ArmRequest in  arming needs a signed token
//   /imu          sensor_msgs/Imu       out  25 Hz
//   /joint_states sensor_msgs/JointState out 25 Hz, left_wheel and right_wheel
//   /odom         nav_msgs/Odometry     out 25 Hz (CONFIG_AIROXR_BASE_ODOM_HZ), wheel odometry:
//   distance from
//                                            the encoders, heading from the gyro
//   /base/state   airoxr_msgs/BaseState out 2 Hz: armed, devices ready, envelope,
//                                            the last refusal or stop
//
// Devices, by name in a hal::Registry: PWM channels left_fwd, left_rev,
// right_fwd, right_rev (one H-bridge per wheel), encoders left_enc and
// right_enc, and imu.
//
// Safety, enforced here in code:
//  - start() checks every device exists and is ready; otherwise nothing is
//    driven and the refusal is logged.
//  - Every /cmd_vel goes through the broker as an actuation: refused (and
//    logged) unless armed and inside the speed envelope (Kconfig).
//  - Arming is a configure action and needs a signed confirmation token.
//  - Deadman: no accepted command for CONFIG_AIROXR_BASE_DEADMAN_MS stops
//    the wheels.
//  - The control loop is watched by the task watchdog; a trip stops the
//    wheels and disarms (on_watchdog_trip).
//  - A sensor that stops reporting while armed stops the wheels and disarms.
//  - Read-back: a wheel commanded to turn whose encoder does not move for
//    a second is logged as health/stall.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "airoxr/action_log.hpp"
#include "airoxr/config.h"
#include "airoxr/hal.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr_msgs/msg/arm_request.hpp"
#include "airoxr_msgs/msg/base_state.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "nav_msgs/msg/odometry.hpp"
#include "sensor_msgs/msg/imu.hpp"
#include "sensor_msgs/msg/joint_state.hpp"
#include "std_msgs/msg/string.hpp"

namespace airoxr::base {

struct Config {
    double wheel_radius_m = 0.05;
    double track_m = 0.30;          ///< distance between the wheels
    double wheel_max_rad_s = 20.0;  ///< motor speed at full duty, unloaded
    double kp = 0.02;               ///< duty per rad/s of wheel speed error
    double max_linear_m_s = CONFIG_AIROXR_BASE_MAX_LINEAR_MM_S / 1000.0;
    double max_angular_rad_s = CONFIG_AIROXR_BASE_MAX_ANGULAR_MRAD_S / 1000.0;
    std::int64_t deadman_ns = CONFIG_AIROXR_BASE_DEADMAN_MS * 1'000'000LL;
    std::int64_t period_ns = 20'000'000;                         ///< control loop: 50 Hz
    std::uint32_t odom_every = 50 / CONFIG_AIROXR_BASE_ODOM_HZ;  ///< periods per /odom
    std::uint32_t pwm_period_ns = 50'000;                        ///< 20 kHz
    std::int64_t stall_ns = 1'000'000'000;
    const char* target = "base";   ///< the target named in tokens and the log
    bool fault_injection = false;  ///< subscribe to /base/fault (tests only)
};

enum class StartError : std::uint8_t {
    kMissingDevice,  ///< a device is not in the registry, wrong kind, or not ready
    kTopics,         ///< a subscription or publisher could not be made
    kLoop,           ///< the control loop could not be started
};

class Controller {
  public:
    struct Counters {
        std::uint32_t accepted = 0;  ///< commands the broker allowed
        std::uint32_t refused = 0;   ///< commands it refused
        std::uint32_t deadman = 0;   ///< deadman stops
        std::uint32_t trips = 0;     ///< watchdog trips
        std::uint32_t stalls = 0;    ///< health/stall reports
    };

    Controller(Node& node, ActionSink& log, hal::Registry& devices,
               const Config& config = Config{}) noexcept;

    /// Entity check, topics, then the control loop on loop (nullptr: no
    /// loop; the caller calls tick(), as unit tests do).
    Status<StartError> start(pal::PeriodicTask* loop) noexcept;

    /// One control period.
    void tick() noexcept;

    /// The task watchdog's trip callback: stop, disarm, and stay disarmed
    /// until a new token arms the base again.
    void on_watchdog_trip(const char* task) noexcept;

    /// Stop the wheels and disarm (shutdown).
    void halt() noexcept;

    /// Make the next control period take ns longer (fault injection).
    void inject_stall(std::int64_t ns) noexcept;

    [[nodiscard]] bool armed() const noexcept;
    /// Last duty sent to each wheel, -1..1.
    [[nodiscard]] double left_duty() const noexcept;
    [[nodiscard]] double right_duty() const noexcept;
    [[nodiscard]] Counters counters() const noexcept;

    /// Wheel odometry since start: x, y (m) and heading (rad) in "odom".
    struct Pose2D {
        double x = 0;
        double y = 0;
        double yaw = 0;
    };
    [[nodiscard]] Pose2D odometry() const noexcept;

  private:
    struct Wheel {
        hal::PwmChannel* fwd = nullptr;
        hal::PwmChannel* rev = nullptr;
        hal::Encoder* enc = nullptr;
        const char* name = "";
        double duty = 0;
        int fwd_permille = -1;  ///< last value sent (-1: none yet)
        int rev_permille = -1;
        double last_pos = 0;
        double speed = 0;
        std::int64_t still_since_ns = 0;
        bool stall_reported = false;
    };

    static void on_cmd_vel(const geometry_msgs::msg::Twist& msg, void* self) noexcept;
    static void on_arm(const airoxr_msgs::msg::ArmRequest& msg, void* self) noexcept;
    static void on_fault(const std_msgs::msg::String& msg, void* self) noexcept;
    static void run(void* self) noexcept;

    void handle_cmd(const geometry_msgs::msg::Twist& msg) noexcept;
    void handle_arm(const airoxr_msgs::msg::ArmRequest& msg) noexcept;
    bool sensors_ready() const noexcept;
    void stop_locked(bool force) noexcept;
    void set_wheel_locked(Wheel& w, double duty, bool force) noexcept;
    void check_stall_locked(Wheel& w, double target, std::int64_t now) noexcept;
    void publish_state(std::int64_t wall) noexcept;
    void publish_odom(std::int64_t wall) noexcept;
    void publish_base_state(std::int64_t wall) noexcept;
    void update_odom_locked(double d_left, double d_right, double dt) noexcept;
    void set_last_event(const char* action, const char* reason) noexcept;
    void log_event(const char* action, const char* target, const char* reason) noexcept;

    Node& node_;
    ActionSink& log_;
    hal::Registry& devices_;
    Config config_;
    hal::Imu* imu_ = nullptr;
    std::array<Wheel, 2> wheels_{};

    mutable pal::Mutex mutex_;
    bool armed_ = false;
    double cmd_linear_ = 0;
    double cmd_angular_ = 0;
    std::int64_t cmd_ns_ = 0;      ///< when the last accepted command arrived
    bool deadman_stopped_ = true;  ///< stopped by the deadman since that command
    std::int64_t last_tick_ns_ = 0;
    std::uint32_t ticks_ = 0;
    Counters counters_{};
    std::int64_t stall_inject_ns_ = 0;
    Pose2D pose_{};
    double odom_v_ = 0;               ///< measured linear speed, m/s
    double odom_w_ = 0;               ///< measured angular speed, rad/s
    mutable pal::Mutex event_mutex_;  ///< guards last_event_ only (taken inside mutex_ too)
    std::array<char, 49> last_event_{};

    std::optional<Publisher<sensor_msgs::msg::Imu>> imu_pub_;
    std::optional<Publisher<sensor_msgs::msg::JointState>> joints_pub_;
    std::optional<Publisher<nav_msgs::msg::Odometry>> odom_pub_;
    std::optional<Publisher<airoxr_msgs::msg::BaseState>> state_pub_;
    sensor_msgs::msg::JointState joints_{};
};

}  // namespace airoxr::base
