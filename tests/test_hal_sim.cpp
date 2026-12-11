// SPDX-License-Identifier: Apache-2.0
// Simulator backend over the in-process loopback transport: outputs publish
// the right CDR on the right key, and inputs are ready only while fresh
// samples arrive.
#include <array>
#include <cstring>

#include "airoxr/cdr.hpp"
#include "airoxr/hal_sim.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/transport.hpp"
#include "airoxr_msgs/msg/sim_encoder.hpp"
#include "airoxr_msgs/msg/sim_imu.hpp"
#include "airoxr_msgs/msg/sim_pwm.hpp"
#include "check.hpp"

using namespace airoxr;
using namespace airoxr::hal;

namespace {

struct PwmSink {
    int count = 0;
    airoxr_msgs::msg::SimPwm last;
};

void on_pwm(Span<const std::uint8_t> payload, Span<const std::uint8_t>, void* ctx) noexcept {
    auto* sink = static_cast<PwmSink*>(ctx);
    if (deserialize(payload.data(), payload.size(), sink->last)) {
        ++sink->count;
    }
}

template <typename Msg>
void publish(LoopbackTransport& t, const char* key, const Msg& msg) {
    std::array<std::uint8_t, 128> buf{};
    auto size = serialize(msg, buf.data(), buf.size());
    CHECK(size.has_value());
    if (size.has_value()) {
        CHECK(t.publish(key, Span<const std::uint8_t>(buf.data(), size.value()),
                        Span<const std::uint8_t>())
                  .has_value());
    }
}

void test_keys() {
    SimKey k{};
    CHECK(make_sim_key(k, "rover", "left_fwd"));
    CHECK(std::strcmp(k.data(), "airoxr/sim/rover/left_fwd") == 0);
    CHECK(!make_sim_key(k, "rover", ""));
    CHECK(!make_sim_key(k, nullptr, "x"));
    CHECK(!make_sim_key(k, "ro/ver", "x"));
    CHECK(!make_sim_key(k, "rover", "**"));
    char longname[kSimKeyMax];
    std::memset(longname, 'a', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    CHECK(!make_sim_key(k, "rover", longname));
    CHECK(k.at(0) == '\0');
}

void test_pwm_out() {
    LoopbackTransport t;
    PwmSink sink;
    CHECK(t.subscribe("airoxr/sim/rover/left_fwd", &on_pwm, &sink).has_value());
    SimPwmOut pwm(t, "rover", "left_fwd");
    CHECK(!pwm.ready());
    CHECK(!pwm.set(20'000, 10'000).has_value());  // not open
    CHECK(pwm.open().has_value());
    CHECK(pwm.ready());
    CHECK(pwm.set_permille(50'000, 400).has_value());
    CHECK(sink.count == 1);
    CHECK(sink.last.period_ns == 50'000);
    CHECK(sink.last.pulse_ns == 20'000);
    CHECK(!pwm.set(1000, 2000).has_value());  // refused, nothing sent
    CHECK(sink.count == 1);

    SimPwmOut bad(t, "rover", "a/b");
    CHECK(!bad.open().has_value());
    CHECK(!bad.ready());
}

void test_encoder_in() {
    LoopbackTransport t;
    SimEncoder enc(t, "rover", "left_enc", 50'000'000);  // 50 ms max age
    CHECK(!enc.ready());
    CHECK(enc.open().has_value());
    // Subscribed, but the simulator has not said anything: not ready.
    CHECK(!enc.ready());
    auto none = enc.position_rad();
    CHECK(!none.has_value() && none.error() == HalError::kNotReady);

    // A registry refuses it too: no driving a robot whose sensors are silent.
    Registry reg;
    CHECK(reg.add("left_enc", enc).has_value());
    auto f = reg.find<Encoder>("left_enc");
    CHECK(!f.has_value() && f.error() == HalError::kNotReady);

    airoxr_msgs::msg::SimEncoder s;
    s.stamp_ns = 1'000'000;
    s.position_rad = 3.25;
    publish(t, "airoxr/sim/rover/left_enc", s);
    CHECK(enc.ready());
    CHECK(reg.find<Encoder>("left_enc").has_value());
    auto p = enc.position_rad();
    CHECK(p.has_value() && p.value() == 3.25);

    // A sample for another device does not change this one.
    s.position_rad = -1.0;
    publish(t, "airoxr/sim/rover/right_enc", s);
    p = enc.position_rad();
    CHECK(p.has_value() && p.value() == 3.25);

    // Garbage is ignored, not decoded into a guess.
    const std::array<std::uint8_t, 3> junk{1, 2, 3};
    CHECK(t.publish("airoxr/sim/rover/left_enc", Span<const std::uint8_t>(junk),
                    Span<const std::uint8_t>())
              .has_value());
    p = enc.position_rad();
    CHECK(p.has_value() && p.value() == 3.25);

    // Silence for longer than max age: stale.
    pal::sleep_ns(80'000'000);
    CHECK(!enc.ready());
    auto stale = enc.position_rad();
    CHECK(!stale.has_value() && stale.error() == HalError::kTimeout);
}

void test_imu_in() {
    LoopbackTransport t;
    SimImu imu(t, "rover", "imu");
    CHECK(imu.open().has_value());
    CHECK(!imu.ready());
    airoxr_msgs::msg::SimImu s;
    s.stamp_ns = 5;
    s.accel = {0.5, -0.25, 9.75};
    s.gyro = {0.0, 0.125, -1.5};
    publish(t, "airoxr/sim/rover/imu", s);
    CHECK(imu.ready());
    auto r = imu.read();
    CHECK(r.has_value());
    if (r.has_value()) {
        CHECK(r.value().accel.at(2) == 9.75);
        CHECK(r.value().accel.at(1) == -0.25);
        CHECK(r.value().gyro.at(2) == -1.5);
    }
}

}  // namespace

AIROXR_TEST_MAIN(hal_sim) {
    test_keys();
    test_pwm_out();
    test_encoder_in();
    test_imu_in();
    return airoxr::test::finish("test_hal_sim");
}
