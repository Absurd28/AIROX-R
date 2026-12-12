// SPDX-License-Identifier: Apache-2.0
// Sample message values shared by test_msgs and msg_golden. The same values are
// written out in tests/check_cdr_against_rosbags.py; keep the two in step.
// All floating-point values are exact in binary, so comparisons are exact.
#pragma once

#include <cstddef>
#include <cstdint>

#include "airoxr/msg_containers.hpp"
#include "airoxr_msgs/msg/action_record.hpp"
#include "airoxr_test_msgs/msg/all_types.hpp"
#include "diagnostic_msgs/msg/diagnostic_array.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "nav_msgs/msg/odometry.hpp"
#include "sensor_msgs/msg/imu.hpp"
#include "sensor_msgs/msg/joint_state.hpp"
#include "std_msgs/msg/bool.hpp"

namespace airoxr::test {

inline airoxr_test_msgs::msg::Inner make_inner(std::uint8_t id, double value, const char* label) {
    airoxr_test_msgs::msg::Inner in;
    in.id = id;
    in.value = value;
    (void)msg_set(in.label, label);
    return in;
}

/// Fill m with the sample. Returns false if a value did not fit (a test bug).
inline bool fill_sample(airoxr_test_msgs::msg::AllTypes& m) {
    bool ok = true;
    m.flag = true;
    m.b = 0xAB;
    m.c = 0x41;
    m.i8 = -5;
    m.u8 = 200;
    m.i16 = -1234;
    m.u16 = 54321;
    m.i32 = -123456789;
    m.u32 = 3000000000U;
    m.i64 = -1234567890123LL;
    m.u64 = 12345678901234567890ULL;
    m.f32 = 1.5F;
    m.f64 = -2.25;
    ok = msg_set(m.text, "hello, robot") && ok;
    ok = msg_set(m.short_text, "eight ch") && ok;
    m.fixed_bytes = {1, 2, 3};
    m.fixed_doubles = {0.5, -0.125};
    ok = msg_set(m.fixed_strings[0], "") && ok;
    ok = msg_set(m.fixed_strings[1], "two") && ok;
    for (std::int32_t v : {-1, 0, 1, 2147483647}) {
        ok = msg_push(m.numbers, v) && ok;
    }
    for (std::int16_t v : {static_cast<std::int16_t>(7), static_cast<std::int16_t>(-7)}) {
        ok = msg_push(m.bounded_numbers, v) && ok;
    }
    for (bool v : {true, false, true}) {
        ok = msg_push(m.flags, v) && ok;
    }
    for (const char* w : {"alpha", "", "gamma"}) {
        ok = msg_resize(m.words, m.words.size() + 1) && msg_set(m.words[m.words.size() - 1], w) &&
             ok;
    }
    for (const char* w : {"ab", "cde"}) {
        ok = msg_resize(m.short_words, m.short_words.size() + 1) &&
             msg_set(m.short_words[m.short_words.size() - 1], w) && ok;
    }
    m.inner = make_inner(9, 6.5, "in");
    ok = msg_push(m.inners, make_inner(1, 1.0, "a")) && ok;
    ok = msg_push(m.inners, make_inner(2, 2.0, "")) && ok;
    m.inner_pair[0] = make_inner(3, 3.0, "x");
    m.inner_pair[1] = make_inner(4, -4.0, "yz");
    m.stamp.sec = -5;
    m.stamp.nanosec = 999999999U;
    m.last = 0x7F;
    return ok;
}

inline bool fill_sample(airoxr_msgs::msg::ActionRecord& m) {
    using airoxr_msgs::msg::ActionRecord;
    bool ok = true;
    m.sequence = 42;
    m.stamp.sec = 1765000000;
    m.stamp.nanosec = 123456789U;
    ok = msg_set(m.node, "wheel_controller") && ok;
    ok = msg_set(m.action, "MotorEnable") && ok;
    ok = msg_set(m.target, "axis/0") && ok;
    m.action_class = ActionRecord::CLASS_ACTUATE;
    m.origin = ActionRecord::ORIGIN_ASSISTANT;
    m.decision = ActionRecord::DECISION_DENY;
    ok = msg_set(m.reason, "not-armed") && ok;
    for (std::size_t i = 0; i < m.prev_hash.size(); ++i) {
        m.prev_hash[i] = static_cast<std::uint8_t>(i);
        m.hash[i] = static_cast<std::uint8_t>(255U - i);
    }
    return ok;
}

// Standard ROS 2 types (check_cdr_against_rosbags.py builds these from ROS 2
// Lyrical's own definitions).
inline bool fill_sample(sensor_msgs::msg::Imu& m) {
    bool ok = true;
    m.header.stamp.sec = 12;
    m.header.stamp.nanosec = 500000000U;
    ok = msg_set(m.header.frame_id, "imu_link") && ok;
    m.orientation.x = 0.0;
    m.orientation.y = 0.0;
    m.orientation.z = 0.0;
    m.orientation.w = 1.0;
    for (std::size_t i = 0; i < 9; ++i) {
        m.orientation_covariance[i] = (i == 0) ? -1.0 : 0.0;
        m.angular_velocity_covariance[i] = 0.0;
        m.linear_acceleration_covariance[i] = 0.5;
    }
    m.angular_velocity.x = 0.25;
    m.angular_velocity.y = -0.5;
    m.angular_velocity.z = 1.0;
    m.linear_acceleration.x = 0.0;
    m.linear_acceleration.y = 0.125;
    m.linear_acceleration.z = 9.75;
    return ok;
}

inline bool fill_sample(sensor_msgs::msg::JointState& m) {
    bool ok = true;
    m.header.stamp.sec = 3;
    m.header.stamp.nanosec = 7U;
    ok = msg_set(m.header.frame_id, "") && ok;
    ok = msg_resize(m.name, m.name.size() + 1) &&
         msg_set(m.name[m.name.size() - 1], "left_wheel") && ok;
    ok = msg_resize(m.name, m.name.size() + 1) &&
         msg_set(m.name[m.name.size() - 1], "right_wheel") && ok;
    ok = msg_push(m.position, 1.5) && ok;
    ok = msg_push(m.position, -2.25) && ok;
    ok = msg_push(m.velocity, 0.5) && ok;
    ok = msg_push(m.velocity, 0.5) && ok;
    return ok;
}

inline bool fill_sample(geometry_msgs::msg::Twist& m) {
    m.linear.x = 0.3;
    m.linear.y = 0.0;
    m.linear.z = 0.0;
    m.angular.x = 0.0;
    m.angular.y = 0.0;
    m.angular.z = -1.5;
    return true;
}

inline bool fill_sample(nav_msgs::msg::Odometry& m) {
    bool ok = true;
    m.header.stamp.sec = 40;
    m.header.stamp.nanosec = 250000000U;
    ok = msg_set(m.header.frame_id, "odom") && ok;
    ok = msg_set(m.child_frame_id, "base_link") && ok;
    m.pose.pose.position.x = 1.25;
    m.pose.pose.position.y = -0.5;
    m.pose.pose.position.z = 0.0;
    m.pose.pose.orientation.x = 0.0;
    m.pose.pose.orientation.y = 0.0;
    m.pose.pose.orientation.z = 0.5;
    m.pose.pose.orientation.w = 0.75;
    for (std::size_t i = 0; i < 36; ++i) {
        m.pose.covariance[i] = (i % 7 == 0) ? 0.01 : 0.0;
        m.twist.covariance[i] = (i % 7 == 0) ? 0.02 : 0.0;
    }
    m.twist.twist.linear.x = 0.3;
    m.twist.twist.linear.y = 0.0;
    m.twist.twist.linear.z = 0.0;
    m.twist.twist.angular.x = 0.0;
    m.twist.twist.angular.y = 0.0;
    m.twist.twist.angular.z = -0.125;
    return ok;
}

inline bool fill_sample(diagnostic_msgs::msg::DiagnosticArray& m) {
    bool ok = true;
    m.header.stamp.sec = 1765400000;
    m.header.stamp.nanosec = 250000000U;
    ok = msg_resize(m.status, 1) && ok;
    if (!ok) {
        return false;
    }
    auto& s = m.status[0];
    s.level = diagnostic_msgs::msg::DiagnosticStatus::WARN;
    ok = msg_set(s.name, "nano_lite: health") && ok;
    ok = msg_set(s.message, "low heap") && ok;
    ok = msg_set(s.hardware_id, "esp8266-00a1b2c3") && ok;
    const char* pairs[][2] = {{"uptime_s", "3600"}, {"free_heap", "9120"}, {"led", "on"}};
    for (const auto& kv : pairs) {
        ok = msg_resize(s.values, s.values.size() + 1) && ok;
        if (!ok) {
            return false;
        }
        ok = msg_set(s.values[s.values.size() - 1].key, kv[0]) && ok;
        ok = msg_set(s.values[s.values.size() - 1].value, kv[1]) && ok;
    }
    return ok;
}

inline bool fill_sample(std_msgs::msg::Bool& m) {
    m.data = true;
    return true;
}

}  // namespace airoxr::test
