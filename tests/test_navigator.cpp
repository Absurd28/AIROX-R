// SPDX-License-Identifier: Apache-2.0
// apps/navigator with a fake base over the loopback transport and a fake
// clock: goals reached (go to, move backwards, turn), goals refused (disarmed,
// too fast, too far), and running goals stopped (stale odometry, the base
// disarming, no progress, cancel, a replacing goal).
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>

#include "../apps/navigator/src/navigator.hpp"
#include "airoxr/broker.hpp"
#include "airoxr/config.h"
#include "airoxr/node.hpp"
#include "airoxr/transport.hpp"
#include "check.hpp"

using namespace airoxr;
using airoxr::nav::Navigator;
using airoxr_msgs::msg::NavGoal;
using airoxr_msgs::msg::NavStatus;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr std::int64_t kPeriodNs = 50'000'000;

std::int64_t g_now = 1'000'000'000;
std::int64_t fake_clock() noexcept {
    return g_now;
}

template <typename S>
bool text_is(const S& s, const char* text) {
    return s.size() == std::strlen(text) && std::memcmp(s.data(), text, s.size()) == 0;
}

/// A differential-drive base that follows /cmd_vel perfectly (unless frozen).
struct FakeBase {
    double x = 0;
    double y = 0;
    double yaw = 0;
    double v = 0;
    double w = 0;
    double max_v = 0;  ///< largest |v| ever commanded
    double max_w = 0;
    int nonzero = 0;  ///< non-zero commands received
    bool frozen = false;
    NavStatus status{};
    int statuses = 0;

    static void on_cmd(const geometry_msgs::msg::Twist& t, void* self) noexcept {
        auto* b = static_cast<FakeBase*>(self);
        b->v = t.linear.x;
        b->w = t.angular.z;
        b->max_v = std::max(b->max_v, std::fabs(b->v));
        b->max_w = std::max(b->max_w, std::fabs(b->w));
        if (b->v != 0.0 || b->w != 0.0) {
            ++b->nonzero;
        }
    }
    static void on_status(const NavStatus& s, void* self) noexcept {
        auto* b = static_cast<FakeBase*>(self);
        b->status = s;
        ++b->statuses;
    }
    void step(double dt) {
        if (frozen) {
            return;
        }
        x += v * std::cos(yaw) * dt;
        y += v * std::sin(yaw) * dt;
        yaw = std::remainder(yaw + w * dt, 2.0 * kPi);
    }
};

struct Rig {
    LoopbackTransport transport;
    ActionLog<128> log;
    Broker broker{"navigator", nullptr, log, &pal::wall_ns};
    Node node{"navigator", transport, &broker, nullptr};
    Node base_node{"base", transport, nullptr, nullptr};
    Navigator nav;
    FakeBase base;
    bool armed = true;
    bool odom_on = true;
    bool state_on = true;
    std::optional<Publisher<nav_msgs::msg::Odometry>> odom_pub;
    std::optional<Publisher<airoxr_msgs::msg::BaseState>> state_pub;
    std::optional<Publisher<NavGoal>> goal_pub;
    std::optional<Publisher<std_msgs::msg::String>> cancel_pub;

    static nav::Config config() {
        nav::Config c;
        c.clock = &fake_clock;
        return c;
    }

    Rig() : nav(node, log, config()) {
        g_now = 1'000'000'000;
        auto o = base_node.advertise<nav_msgs::msg::Odometry>("/odom");
        auto s = base_node.advertise<airoxr_msgs::msg::BaseState>("/base/state");
        auto g = base_node.advertise<NavGoal>("/nav/goal");
        auto c = base_node.advertise<std_msgs::msg::String>("/nav/cancel");
        CHECK(o.has_value() && s.has_value() && g.has_value() && c.has_value());
        if (o.has_value() && s.has_value() && g.has_value() && c.has_value()) {
            odom_pub.emplace(o.value());
            state_pub.emplace(s.value());
            goal_pub.emplace(g.value());
            cancel_pub.emplace(c.value());
        }
        CHECK(base_node.subscribe<geometry_msgs::msg::Twist>("/cmd_vel", &FakeBase::on_cmd, &base));
        CHECK(base_node.subscribe<NavStatus>("/nav/status", &FakeBase::on_status, &base));
        CHECK(nav.start(nullptr).has_value());
        publish_inputs();
    }

    void publish_inputs() {
        if (odom_on) {
            nav_msgs::msg::Odometry m{};
            m.pose.pose.position.x = base.x;
            m.pose.pose.position.y = base.y;
            m.pose.pose.orientation.z = std::sin(base.yaw / 2.0);
            m.pose.pose.orientation.w = std::cos(base.yaw / 2.0);
            CHECK(odom_pub->publish(m).has_value());
        }
        if (state_on) {
            airoxr_msgs::msg::BaseState st{};
            st.armed = armed;
            st.devices_ready = true;
            st.max_linear = 0.5;
            st.max_angular = 3.0;
            CHECK(state_pub->publish(st).has_value());
        }
    }

    /// One period: the navigator acts, time passes, the base moves and reports.
    void period() {
        nav.tick();
        g_now += kPeriodNs;
        base.step(static_cast<double>(kPeriodNs) / 1e9);
        publish_inputs();
    }

    /// Run until the goal is no longer driving, or max_s of fake time.
    void run(double max_s) {
        const auto n = static_cast<int>(max_s / (static_cast<double>(kPeriodNs) / 1e9));
        for (int i = 0; i < n && nav.snapshot().state == NavStatus::DRIVING; ++i) {
            period();
        }
        nav.tick();  // sends the final stop and status
    }

    void send(std::uint8_t kind, double a, double b, double speed, const char* label = "",
              const char* id = nullptr) {
        NavGoal g{};
        std::array<char, 16> fresh{};
        (void)std::snprintf(fresh.data(), fresh.size(), "g%d", ++goals_sent);  // NOLINT
        CHECK(msg_set(g.id, id != nullptr ? id : fresh.data()));
        CHECK(msg_set(g.label, label));
        g.kind = kind;
        g.origin = ActionRecord::ORIGIN_ASSISTANT;
        g.speed = speed;
        if (kind == NavGoal::GOTO) {
            g.x = a;
            g.y = b;
        } else if (kind == NavGoal::MOVE) {
            g.distance = a;
        } else {
            g.angle = a;
        }
        CHECK(goal_pub->publish(g).has_value());
    }

    int goals_sent = 0;
    [[nodiscard]] std::size_t count(const char* action) const {
        std::size_t n = 0;
        for (std::size_t i = 0; i < log.size(); ++i) {
            n += text_is(log.at(i).action, action) ? 1U : 0U;
        }
        return n;
    }

    [[nodiscard]] bool logged(const char* action, const char* reason) const {
        for (std::size_t i = 0; i < log.size(); ++i) {
            if (text_is(log.at(i).action, action) && text_is(log.at(i).reason, reason)) {
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] bool stopped() const { return base.v == 0.0 && base.w == 0.0; }
};

void test_goto_reaches_the_goal() {
    Rig rig;
    rig.send(NavGoal::GOTO, 2.0, 1.0, 0.0, "charger");
    CHECK(rig.nav.snapshot().state == NavStatus::DRIVING);
    CHECK(rig.logged("nav/goal", "none"));  // the broker allowed and logged it
    CHECK(text_is(rig.log.at(rig.log.size() - 1).target, "charger"));
    CHECK(rig.log.at(rig.log.size() - 1).origin == ActionRecord::ORIGIN_ASSISTANT);
    rig.run(30.0);
    CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
    CHECK(std::hypot(rig.base.x - 2.0, rig.base.y - 1.0) <= 0.05);
    CHECK(rig.stopped());
    CHECK(rig.base.status.state == NavStatus::ARRIVED);
    CHECK(text_is(rig.base.status.label, "charger"));
    CHECK(text_is(rig.base.status.id, "g1"));
    // Default speed 0.3 m/s, never above 90 % of the envelope.
    CHECK(rig.base.max_v <= 0.3 + 1e-9);
    CHECK(rig.base.max_w <= 0.8 + 1e-9);
}

void test_goto_behind_turns_first() {
    Rig rig;
    rig.send(NavGoal::GOTO, -1.0, 0.0, 0.2);
    rig.period();
    CHECK(std::fabs(rig.base.v) < 1e-9);  // a goal behind: turn in place first
    CHECK(std::fabs(rig.base.w) > 0.2);
    rig.run(30.0);
    CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
    CHECK(std::hypot(rig.base.x + 1.0, rig.base.y) <= 0.05);
    CHECK(rig.base.max_v <= 0.2 + 1e-9);
}

void test_move_backwards_and_turn() {
    Rig rig;
    rig.send(NavGoal::MOVE, -0.5, 0.0, 0.0);
    rig.run(20.0);
    CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
    CHECK(std::fabs(rig.base.x + 0.5) <= 0.05);
    CHECK(std::fabs(rig.base.y) <= 0.01);

    rig.send(NavGoal::TURN, kPi / 2.0, 0.0, 0.0);
    rig.run(20.0);
    CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
    CHECK(std::fabs(rig.base.yaw - kPi / 2.0) <= 0.03);
    CHECK(std::fabs(rig.base.x + 0.5) <= 0.06);  // turned in place

    rig.send(NavGoal::TURN, -2.0 * kPi, 0.0, 0.0);  // a full turn right
    rig.run(30.0);
    CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
    CHECK(std::fabs(std::remainder(rig.base.yaw - kPi / 2.0, 2.0 * kPi)) <= 0.03);
}

void test_refused_goals() {
    {
        Rig rig;
        rig.armed = false;
        rig.publish_inputs();
        rig.send(NavGoal::GOTO, 1.0, 0.0, 0.0);
        const auto s = rig.nav.snapshot();
        CHECK(s.state == NavStatus::FAILED);
        CHECK(std::strcmp(s.reason.data(), "refused:not-armed") == 0);
        CHECK(rig.logged("nav/goal", "not-armed"));
        rig.run(1.0);
        CHECK(rig.base.nonzero == 0);
        CHECK(rig.base.status.state == NavStatus::FAILED);
    }
    {
        Rig rig;
        rig.send(NavGoal::MOVE, 1.0, 0.0, 5.0);  // 5 m/s: outside the 0.5 m/s envelope
        CHECK(std::strcmp(rig.nav.snapshot().reason.data(), "refused:outside-envelope") == 0);
        CHECK(rig.logged("nav/goal", "outside-envelope"));
        rig.send(NavGoal::GOTO, 30.0, 0.0, 0.0);  // farther than max_goal_m
        CHECK(std::strcmp(rig.nav.snapshot().reason.data(), "refused:outside-envelope") == 0);
        rig.send(NavGoal::MOVE, std::nan(""), 0.0, 0.0);
        CHECK(std::strcmp(rig.nav.snapshot().reason.data(), "refused:outside-envelope") == 0);
        rig.send(7, 1.0, 0.0, 0.0);  // no such kind
        CHECK(std::strcmp(rig.nav.snapshot().reason.data(), "refused:outside-envelope") == 0);
        rig.run(1.0);
        CHECK(rig.base.nonzero == 0);
    }
    {
        Rig rig;
        rig.odom_on = false;
        g_now += 1'000'000'000;  // the only /odom is a second old
        rig.publish_inputs();
        rig.send(NavGoal::MOVE, 1.0, 0.0, 0.0);
        CHECK(rig.nav.snapshot().state == NavStatus::FAILED);
        CHECK(rig.base.nonzero == 0);
    }
}

void test_repeated_goal_is_answered_not_restarted() {
    Rig rig;
    rig.send(NavGoal::MOVE, 0.5, 0.0, 0.0, "", "same");
    for (int i = 0; i < 10; ++i) {
        rig.period();
    }
    const double x = rig.base.x;
    rig.send(NavGoal::MOVE, 0.5, 0.0, 0.0, "", "same");  // the sender heard nothing: sends again
    rig.period();
    CHECK(rig.count("nav/goal") == 1);  // decided once
    CHECK(rig.nav.snapshot().state == NavStatus::DRIVING);
    CHECK(text_is(rig.base.status.id, "same"));
    rig.run(10.0);
    CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
    CHECK(std::fabs(rig.base.x - 0.5) <= 0.05);  // 0.5 m from the start, not from where it was
    CHECK(x > 0.0);
    rig.send(NavGoal::MOVE, 0.5, 0.0, 0.0, "", "same");  // arrives late, after the goal finished
    rig.period();
    CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
    CHECK(rig.count("nav/goal") == 1);
    CHECK(std::fabs(rig.base.x - 0.5) <= 0.05);
}

void test_running_goal_stops() {
    {
        Rig rig;
        rig.send(NavGoal::MOVE, 2.0, 0.0, 0.0);
        for (int i = 0; i < 10; ++i) {
            rig.period();
        }
        CHECK(!rig.stopped());
        rig.odom_on = false;  // odometry goes quiet
        rig.run(2.0);
        CHECK(std::strcmp(rig.nav.snapshot().reason.data(), "odom-stale") == 0);
        CHECK(rig.stopped());
        CHECK(rig.logged("nav/goal", "odom-stale"));
    }
    {
        Rig rig;
        rig.send(NavGoal::MOVE, 2.0, 0.0, 0.0);
        rig.period();
        rig.armed = false;  // the base disarms (deadman, watchdog, an operator)
        rig.run(2.0);
        CHECK(std::strcmp(rig.nav.snapshot().reason.data(), "base-disarmed") == 0);
        CHECK(rig.stopped());
    }
    {
        Rig rig;
        rig.base.frozen = true;  // the wheels spin but the robot does not move
        rig.send(NavGoal::MOVE, 1.0, 0.0, 0.0);
        rig.run(10.0);
        CHECK(std::strcmp(rig.nav.snapshot().reason.data(), "no-progress") == 0);
        CHECK(rig.stopped());
        CHECK(rig.logged("nav/goal", "no-progress"));
    }
    {
        Rig rig;
        rig.send(NavGoal::MOVE, 2.0, 0.0, 0.0);
        rig.period();
        std_msgs::msg::String text{};
        CHECK(rig.cancel_pub->publish(text).has_value());
        rig.nav.tick();
        CHECK(rig.nav.snapshot().state == NavStatus::CANCELLED);
        CHECK(rig.stopped());
        CHECK(rig.base.status.state == NavStatus::CANCELLED);
    }
    {
        Rig rig;
        rig.send(NavGoal::MOVE, 2.0, 0.0, 0.0, "first");
        rig.period();
        rig.send(NavGoal::TURN, 1.0, 0.0, 0.0, "second");  // replaces the first
        CHECK(rig.nav.snapshot().state == NavStatus::DRIVING);
        rig.run(10.0);
        CHECK(rig.nav.snapshot().state == NavStatus::ARRIVED);
        CHECK(text_is(rig.base.status.label, "second"));
    }
}

void test_timeout() {
    Rig rig;
    rig.send(NavGoal::MOVE, 1.0, 0.0, 0.1);
    // Expected 10 s at 0.1 m/s; the limit is 3 x 10 s + 10 s. Creep forward
    // just fast enough to count as progress, but never arrive.
    for (int i = 0; i < 1000 && rig.nav.snapshot().state == NavStatus::DRIVING; ++i) {
        rig.nav.tick();
        g_now += kPeriodNs;
        rig.base.x = std::min(rig.base.x + 0.0012, 0.9);  // 2.4 cm/s, stops short
        rig.publish_inputs();
    }
    const auto s = rig.nav.snapshot();
    CHECK(s.state == NavStatus::FAILED);
    CHECK(std::strcmp(s.reason.data(), "no-progress") == 0 ||
          std::strcmp(s.reason.data(), "timeout") == 0);
}

}  // namespace

AIROXR_TEST_MAIN(navigator) {
    // The navigator reads /odom (about 730 bytes of CDR); Nano Lite's 512-byte
    // MTU (nano-coop) cannot carry it, and that variant runs no navigator.
    if (CONFIG_AIROXR_TRANSPORT_MTU < 1024) {
        std::printf("test_navigator: skipped (MTU %d is too small for /odom)\n",
                    CONFIG_AIROXR_TRANSPORT_MTU);
        return 0;
    }
    test_goto_reaches_the_goal();
    test_goto_behind_turns_first();
    test_move_backwards_and_turn();
    test_refused_goals();
    test_repeated_goal_is_answered_not_restarted();
    test_running_goal_stops();
    test_timeout();
    return airoxr::test::finish("test_navigator");
}
