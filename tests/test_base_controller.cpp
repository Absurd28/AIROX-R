// SPDX-License-Identifier: Apache-2.0
// apps/base_controller with fake devices over the loopback transport: the
// entity check, arming by token, the envelope, kinematics, the deadman, a
// lost sensor, read-back (stall) and a watchdog trip.
#include <array>
#include <cmath>
#include <cstring>
#include <optional>

#include "../apps/base_controller/src/controller.hpp"
#include "airoxr/broker.hpp"
#include "airoxr/hal.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/token.hpp"
#include "airoxr/transport.hpp"
#include "airoxr/watchdog.hpp"
#include "check.hpp"
#include "crypto_helpers.hpp"

using namespace airoxr;
using airoxr::base::Controller;
using airoxr::test::kSecond;
using airoxr::test::TestSigner;

namespace {

class FakePwm final : public hal::PwmChannel {
  public:
    [[nodiscard]] bool ready() const noexcept override { return true; }
    Status<hal::HalError> set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept override {
        period = period_ns;
        pulse = pulse_ns;
        ++writes;
        return Ok{};
    }
    [[nodiscard]] double duty() const { return period ? double(pulse) / period : 0.0; }
    std::uint32_t period = 0;
    std::uint32_t pulse = 0;
    int writes = 0;
};

class FakeEncoder final : public hal::Encoder {
  public:
    [[nodiscard]] bool ready() const noexcept override { return ok; }
    Result<double, hal::HalError> position_rad() noexcept override {
        if (!ok) {
            return make_error(hal::HalError::kTimeout);
        }
        return pos;
    }
    double pos = 0;
    bool ok = true;
};

class FakeImu final : public hal::Imu {
  public:
    [[nodiscard]] bool ready() const noexcept override { return true; }
    Result<hal::ImuSample, hal::HalError> read() noexcept override {
        hal::ImuSample s;
        s.accel = {0.0, 0.0, 9.81};
        return s;
    }
};

Controller* g_ctl = nullptr;
void trip(const char* task, void*) noexcept {
    if (g_ctl != nullptr) {
        g_ctl->on_watchdog_trip(task);
    }
}

template <typename S>
bool text_is(const S& s, const char* text) {
    return s.size() == std::strlen(text) && std::memcmp(s.data(), text, s.size()) == 0;
}

/// Everything one test needs: devices, broker, node, controller.
struct Rig {
    LoopbackTransport transport;
    ActionLog<128> log;
    TestSigner op{7, 1};
    std::array<TrustedKey, 1> keys{};
    std::array<NonceSlot, 8> nonces{};
    TokenVerifier verifier{Span<const TrustedKey>(keys), Span<NonceSlot>(nonces)};
    Broker broker{"base_controller", &verifier, log, &pal::wall_ns};
    TaskWatchdog watchdog{"base_controller", &log, &trip, nullptr};
    Node node{"base_controller", transport, &broker, &watchdog};
    Node operator_node{"teleop", transport, nullptr, nullptr};
    FakePwm lf, lr, rf, rr;
    FakeEncoder le, re;
    FakeImu imu;
    hal::Registry reg;
    Controller ctl;
    std::uint8_t nonce = 1;
    std::optional<Publisher<airoxr_msgs::msg::ArmRequest>> arm_pub;
    std::optional<Publisher<geometry_msgs::msg::Twist>> cmd_pub;

    explicit Rig(bool all_devices = true) : ctl(node, log, reg) {
        keys.at(0) = op.trusted();  // the verifier holds a view of keys
        CHECK(reg.add("left_fwd", lf).has_value());
        CHECK(reg.add("left_rev", lr).has_value());
        CHECK(reg.add("right_fwd", rf).has_value());
        if (all_devices) {
            CHECK(reg.add("right_rev", rr).has_value());
        }
        CHECK(reg.add("left_enc", le).has_value());
        CHECK(reg.add("right_enc", re).has_value());
        CHECK(reg.add("imu", imu).has_value());
        auto a = operator_node.advertise<airoxr_msgs::msg::ArmRequest>("/base/arm");
        auto c = operator_node.advertise<geometry_msgs::msg::Twist>("/cmd_vel");
        CHECK(a.has_value() && c.has_value());
        if (a.has_value() && c.has_value()) {
            arm_pub.emplace(a.value());
            cmd_pub.emplace(c.value());
        }
        g_ctl = &ctl;
    }
    ~Rig() { g_ctl = nullptr; }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    void arm(const char* action = "base/arm", bool expect = true) {
        airoxr_msgs::msg::ArmRequest req{};
        req.arm = true;
        req.confirmation.token = op.token(action, "base", nonce++, pal::wall_ns() + 60 * kSecond);
        std::array<std::uint8_t, 256> bytes{};
        const auto n = serialize(req.confirmation.token, bytes.data(), bytes.size());
        CHECK(n.has_value());
        if (n.has_value()) {
            crypto_ed25519_sign(req.confirmation.signature.data(), op.secret.data(), bytes.data(),
                                n.value());
        }
        CHECK(arm_pub && arm_pub->publish(req).has_value());
        CHECK(ctl.armed() == expect);
    }

    void drive(double v, double w) {
        geometry_msgs::msg::Twist t{};
        t.linear.x = v;
        t.angular.z = w;
        CHECK(cmd_pub && cmd_pub->publish(t).has_value());
    }

    [[nodiscard]] const ActionRecord& last() const { return log.at(log.size() - 1); }
    [[nodiscard]] bool still() const {
        return lf.pulse == 0 && lr.pulse == 0 && rf.pulse == 0 && rr.pulse == 0;
    }
};

void test_missing_device_is_refused() {
    Rig rig(false);  // no right_rev
    auto r = rig.ctl.start(nullptr);
    CHECK(!r.has_value() && r.error() == base::StartError::kMissingDevice);
    CHECK(rig.lf.writes == 0 && rig.rf.writes == 0);  // nothing driven
    CHECK(text_is(rig.last().action, "base/start"));
    CHECK(text_is(rig.last().reason, "not-found:right_rev"));
    CHECK(rig.last().decision == ActionRecord::DECISION_DENY);
}

void test_not_ready_device_is_refused() {
    Rig rig;
    rig.le.ok = false;
    CHECK(!rig.ctl.start(nullptr).has_value());
    CHECK(rig.lf.writes == 0);
    CHECK(text_is(rig.last().reason, "not-ready:left_enc"));
}

void test_disarmed_command_is_refused() {
    Rig rig;
    CHECK(rig.ctl.start(nullptr).has_value());
    CHECK(rig.still());
    rig.drive(0.3, 0.0);
    rig.ctl.tick();
    CHECK(rig.still());
    CHECK(text_is(rig.last().action, "base/drive"));
    CHECK(text_is(rig.last().reason, "not-armed"));
    CHECK(rig.ctl.counters().refused == 1);
}

void test_arming_needs_the_right_token() {
    Rig rig;
    CHECK(rig.ctl.start(nullptr).has_value());
    rig.arm("base/other", false);  // signed, but for another action
    CHECK(text_is(rig.last().action, "base/arm"));
    CHECK(rig.last().decision != ActionRecord::DECISION_ALLOW);
    rig.arm();
    CHECK(rig.last().decision == ActionRecord::DECISION_ALLOW);
    // Armed, but nothing moves until a command arrives.
    rig.ctl.tick();
    CHECK(rig.still());
}

void test_forward_and_turn() {
    Rig rig;
    CHECK(rig.ctl.start(nullptr).has_value());
    rig.arm();
    rig.drive(0.3, 0.0);
    CHECK(text_is(rig.last().action, "base/drive"));
    CHECK(rig.last().decision == ActionRecord::DECISION_ALLOW);
    rig.ctl.tick();
    // 0.3 m/s on 0.05 m wheels is 6 rad/s: 30 % of the motor's 20 rad/s,
    // plus kp * 6 rad/s (0.12) because the encoders have not moved yet.
    CHECK(std::fabs(rig.lf.duty() - 0.42) < 0.01);
    CHECK(std::fabs(rig.rf.duty() - 0.42) < 0.01);
    CHECK(rig.lr.pulse == 0 && rig.rr.pulse == 0);

    rig.drive(0.0, 1.0);  // turn left in place
    rig.ctl.tick();
    CHECK(rig.ctl.right_duty() > 0.05);
    CHECK(rig.ctl.left_duty() < -0.05);
    CHECK(rig.lr.pulse > 0 && rig.lf.pulse == 0);  // left wheel in reverse

    rig.drive(-0.2, 0.0);
    rig.ctl.tick();
    CHECK(rig.lr.pulse > 0 && rig.rr.pulse > 0 && rig.lf.pulse == 0 && rig.rf.pulse == 0);
}

void test_outside_envelope_is_refused() {
    Rig rig;
    CHECK(rig.ctl.start(nullptr).has_value());
    rig.arm();
    rig.drive(0.3, 0.0);
    rig.ctl.tick();
    CHECK(!rig.still());
    rig.drive(5.0, 0.0);
    CHECK(text_is(rig.last().reason, "outside-envelope"));
    rig.ctl.tick();
    CHECK(rig.still());  // refused, and the earlier motion stopped
    rig.drive(std::nan(""), 0.0);
    CHECK(text_is(rig.last().reason, "outside-envelope"));
    rig.drive(0.0, 50.0);
    CHECK(text_is(rig.last().reason, "outside-envelope"));
    CHECK(rig.ctl.counters().refused == 3);
}

void test_deadman() {
    Rig rig;
    CHECK(rig.ctl.start(nullptr).has_value());
    rig.arm();
    rig.drive(0.3, 0.0);
    rig.ctl.tick();
    CHECK(!rig.still());
    pal::sleep_ns(300'000'000);
    rig.ctl.tick();
    CHECK(!rig.still());  // 0.3 s: still within the deadman
    pal::sleep_ns(300'000'000);
    rig.ctl.tick();
    CHECK(rig.still());
    CHECK(rig.ctl.counters().deadman == 1);
    CHECK(text_is(rig.last().action, "health/deadman"));
    CHECK(rig.ctl.armed());  // still armed: a new command moves it again
    rig.drive(0.3, 0.0);
    rig.ctl.tick();
    CHECK(!rig.still());
}

void test_lost_encoder_stops_and_disarms() {
    Rig rig;
    CHECK(rig.ctl.start(nullptr).has_value());
    rig.arm();
    rig.drive(0.3, 0.0);
    rig.ctl.tick();
    CHECK(!rig.still());
    rig.re.ok = false;
    rig.ctl.tick();
    CHECK(rig.still());
    CHECK(!rig.ctl.armed());
    CHECK(text_is(rig.last().action, "health/device"));
    rig.re.ok = true;
    rig.drive(0.3, 0.0);  // disarmed now: refused
    rig.ctl.tick();
    CHECK(rig.still());
}

void test_stall_is_reported() {
    Rig rig;
    CHECK(rig.ctl.start(nullptr).has_value());
    rig.arm();
    // The left wheel follows; the right one's encoder never moves.
    for (int i = 0; i < 60; ++i) {
        rig.drive(0.3, 0.0);
        rig.le.pos += 6.0 * 0.02;
        rig.ctl.tick();
        pal::sleep_ns(20'000'000);
    }
    CHECK(rig.ctl.counters().stalls == 1);
    bool found = false;
    for (std::size_t i = 0; i < rig.log.size(); ++i) {
        const ActionRecord& r = rig.log.at(i);
        if (text_is(r.action, "health/stall")) {
            found = true;
            CHECK(text_is(r.target, "right_wheel"));
        }
    }
    CHECK(found);
}

void test_watchdog_trip_stops_the_wheels() {
    Rig rig;
    pal::PeriodicTask loop;
    CHECK(rig.watchdog.start(5'000'000));
    CHECK(rig.ctl.start(&loop).has_value());
    rig.arm();
    for (int i = 0; i < 10; ++i) {  // keep the deadman fed for 0.2 s
        rig.drive(0.3, 0.0);
        pal::sleep_ns(20'000'000);
    }
    CHECK(!rig.still());
    rig.ctl.inject_stall(400'000'000);
    pal::sleep_ns(200'000'000);  // the loop is stuck; its deadline is 60 ms
    CHECK(rig.still());
    CHECK(!rig.ctl.armed());
    CHECK(rig.ctl.counters().trips >= 1);
    bool logged = false;
    for (std::size_t i = 0; i < rig.log.size(); ++i) {
        logged = logged || text_is(rig.log.at(i).action, "health/watchdog");
    }
    CHECK(logged);
    pal::sleep_ns(300'000'000);  // the loop recovers, but stays disarmed
    rig.drive(0.3, 0.0);
    pal::sleep_ns(60'000'000);
    CHECK(rig.still());
    loop.stop();
    rig.watchdog.stop();
}

}  // namespace

AIROXR_TEST_MAIN(base_controller) {
    test_missing_device_is_refused();
    test_not_ready_device_is_refused();
    test_disarmed_command_is_refused();
    test_arming_needs_the_right_token();
    test_forward_and_turn();
    test_outside_envelope_is_refused();
    test_deadman();
    test_lost_encoder_stops_and_disarms();
    test_stall_is_reported();
    test_watchdog_trip_stops_the_wheels();
    return airoxr::test::finish("test_base_controller");
}
