// SPDX-License-Identifier: Apache-2.0
// Navigator: drives a differential-drive base to a goal with /cmd_vel, from
// wheel odometry. It is what an operator or the assistant (AIRA-R) asks to
// move the robot: the assistant names a goal, and this code, not a model,
// closes the loop.
//
//   /nav/goal    airoxr_msgs/NavGoal   in   go to (x, y), move a distance, or turn
//   /nav/cancel  std_msgs/String       in   stop the goal in progress (any text)
//   /odom        nav_msgs/Odometry     in   from apps/base_controller
//   /base/state  airoxr_msgs/BaseState in   armed, and the speed envelope
//   /cmd_vel     geometry_msgs/Twist   out  20 Hz while a goal runs
//   /nav/status  airoxr_msgs/NavStatus out  5 Hz, and at once on every change
//
// Safety, enforced here in code (the base enforces its own limits as well):
//  - Every goal goes through the broker as an actuation ("nav/goal"):
//    refused and logged unless the base reports itself armed and the goal is
//    well formed, within reach (Config::max_goal_m) and inside the base's
//    speed envelope.
//  - Speeds are capped below the base's envelope (Config::envelope_share).
//  - A running goal stops (zero /cmd_vel), fails and is logged when odometry
//    goes stale, the base disarms or goes quiet, no progress is made for
//    Config::progress_ns, or it runs past its time limit.
//  - The control loop is watched by the task watchdog; a trip stops the goal.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "airoxr/action_log.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr_msgs/msg/base_state.hpp"
#include "airoxr_msgs/msg/nav_goal.hpp"
#include "airoxr_msgs/msg/nav_status.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "nav_msgs/msg/odometry.hpp"
#include "std_msgs/msg/string.hpp"

namespace airoxr::nav {

using MonotonicNs = std::int64_t (*)() noexcept;

struct Config {
    double default_speed = 0.3;        ///< m/s when a goal gives none (AIRA-R's guard assumes 0.3)
    double default_turn = 0.8;         ///< rad/s when a goal gives none
    double min_speed = 0.05;           ///< m/s: slowest useful drive speed
    double min_turn = 0.25;            ///< rad/s: slowest useful turn rate
    double kp_linear = 1.0;            ///< m/s per m still to go
    double kp_heading = 2.0;           ///< rad/s per rad of heading error
    double heading_gate_rad = 0.35;    ///< turn in place first if the error is larger
    double near_m = 0.15;              ///< closer than this, never turn in place
    double goal_tolerance_m = 0.05;    ///< GOTO and MOVE: arrived when this close
    double turn_tolerance_rad = 0.03;  ///< TURN: arrived when this close
    double envelope_share = 0.9;       ///< speeds stay below this share of the envelope
    double max_goal_m = 20.0;          ///< farthest goal accepted
    double progress_m = 0.02;          ///< progress smaller than this does not count
    double progress_rad = 0.05;
    std::int64_t period_ns = 50'000'000;          ///< control loop: 20 Hz
    std::int64_t odom_stale_ns = 300'000'000;     ///< older odometry stops the goal
    std::int64_t state_stale_ns = 1'500'000'000;  ///< older /base/state stops the goal
    std::int64_t progress_ns = 3'000'000'000;     ///< no progress this long: fail
    std::int64_t timeout_slack_ns = 10'000'000'000;
    MonotonicNs clock = &pal::monotonic_ns;  ///< tests give a fake clock
};

enum class StartError : std::uint8_t {
    kTopics,  ///< a subscription or publisher could not be made
    kLoop,    ///< the control loop could not be started
};

class Navigator {
  public:
    using State = std::uint8_t;  ///< airoxr_msgs::msg::NavStatus::IDLE etc.

    struct Snapshot {
        State state = 0;
        double remaining = 0;
        std::array<char, 33> id{};
        std::array<char, 49> reason{};
    };

    Navigator(Node& node, ActionSink& log, const Config& config = Config{}) noexcept;

    /// Topics, then the control loop on loop (nullptr: the caller calls
    /// tick(), as unit tests do).
    Status<StartError> start(pal::PeriodicTask* loop) noexcept;

    /// One control period.
    void tick() noexcept;

    /// The task watchdog's trip callback: stop the goal.
    void on_watchdog_trip(const char* task) noexcept;

    /// Stop any goal (shutdown).
    void halt() noexcept;

    [[nodiscard]] Snapshot snapshot() const noexcept;

  private:
    struct Pose {
        double x = 0;
        double y = 0;
        double yaw = 0;
    };
    struct Command {
        double v = 0;
        double w = 0;
        double remaining = 0;
        double heading_err = 0;  ///< GOTO: |heading error| (rad), also counts as progress
        bool arrived = false;
    };

    static void on_goal(const airoxr_msgs::msg::NavGoal& msg, void* self) noexcept;
    static void on_cancel(const std_msgs::msg::String& msg, void* self) noexcept;
    static void on_odom(const nav_msgs::msg::Odometry& msg, void* self) noexcept;
    static void on_state(const airoxr_msgs::msg::BaseState& msg, void* self) noexcept;
    static void run(void* self) noexcept;

    void handle_goal(const airoxr_msgs::msg::NavGoal& msg) noexcept;
    [[nodiscard]] bool goal_inside_locked(const airoxr_msgs::msg::NavGoal& msg, double speed,
                                          double turn) const noexcept;
    [[nodiscard]] const char* stop_reason_locked(std::int64_t now) const noexcept;
    [[nodiscard]] Command command_locked() noexcept;
    [[nodiscard]] Command command_goto_locked() const noexcept;
    [[nodiscard]] Command command_move_locked() const noexcept;
    [[nodiscard]] Command command_turn_locked() noexcept;
    void check_progress_locked(const Command& c, std::int64_t now) noexcept;
    void finish_locked(State state, const char* reason) noexcept;
    void send_cmd(double v, double w) noexcept;
    void publish_status() noexcept;
    void log_event(const char* action, const char* target, const char* reason) noexcept;

    Node& node_;
    ActionSink& log_;
    Config config_;

    mutable pal::Mutex mutex_;
    // Inputs.
    Pose pose_{};
    std::int64_t odom_ns_ = 0;  ///< when the last /odom arrived (0: never)
    bool base_armed_ = false;
    double max_linear_ = 0;
    double max_angular_ = 0;
    std::int64_t state_ns_ = 0;  ///< when the last /base/state arrived (0: never)
    // The goal.
    airoxr_msgs::msg::NavGoal goal_{};
    State state_ = 0;
    double speed_ = 0;
    double turn_ = 0;
    Pose start_{};
    double turned_ = 0;    ///< TURN: angle turned so far
    double last_yaw_ = 0;  ///< TURN: yaw at the previous period
    double remaining_ = 0;
    double best_ = 0;      ///< smallest remaining so far
    double best_err_ = 0;  ///< GOTO: smallest heading error so far
    std::int64_t best_ns_ = 0;
    std::int64_t deadline_ns_ = 0;
    std::array<char, 49> reason_{};
    // Outputs.
    bool stop_pending_ = false;    ///< a zero /cmd_vel is owed
    bool status_pending_ = false;  ///< a /nav/status is owed now
    std::uint32_t ticks_ = 0;

    std::optional<Publisher<geometry_msgs::msg::Twist>> cmd_pub_;
    std::optional<Publisher<airoxr_msgs::msg::NavStatus>> status_pub_;
};

}  // namespace airoxr::nav
