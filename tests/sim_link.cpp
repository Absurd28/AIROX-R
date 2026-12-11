// SPDX-License-Identifier: Apache-2.0
// The sim backend against the real simulator, through a real Zenoh router
// (run by tests/with_zenohd.sh and tests/with_sim.sh): PWM written here turns
// MuJoCo's wheels, and the encoders and IMU read here report it.
//
//   sim_link <robot>      (router address in AIROXR_ZENOH_LOCATOR)
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "airoxr/cdr.hpp"
#include "airoxr/hal_sim.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "airoxr_msgs/msg/sim_imu.hpp"
#include "check.hpp"

using namespace airoxr;
using namespace airoxr::hal;

namespace {

constexpr std::uint32_t kPeriod = 50'000;

bool wait_ready(const Device& d, std::int64_t timeout_ns) {
    const std::int64_t end = pal::monotonic_ns() + timeout_ns;
    while (!d.ready()) {
        if (pal::monotonic_ns() > end) {
            return false;
        }
        pal::sleep_ns(10'000'000);
    }
    return true;
}

// The simulator's own clock, from the stamp of its latest IMU sample.
std::atomic<std::int64_t> g_sim_ns{-1};

void on_imu_stamp(Span<const std::uint8_t> payload, Span<const std::uint8_t> /*attachment*/,
                  void* /*ctx*/) noexcept {
    airoxr_msgs::msg::SimImu msg;
    if (deserialize(payload.data(), payload.size(), msg)) {
        g_sim_ns = msg.stamp_ns;
    }
}

// Wait until the simulator's clock reaches sim_ns, or timeout_ns of real time.
bool wait_sim_time(std::int64_t sim_ns, std::int64_t timeout_ns) {
    const std::int64_t end = pal::monotonic_ns() + timeout_ns;
    while (g_sim_ns.load() < sim_ns) {
        if (pal::monotonic_ns() > end) {
            return false;
        }
        pal::sleep_ns(10'000'000);
    }
    return true;
}

double position(Encoder& e) {
    auto p = e.position_rad();
    CHECK(p.has_value());
    return p.has_value() ? p.value() : std::nan("");
}

}  // namespace

int main(int argc, char** argv) {
    const char* locator = std::getenv("AIROXR_ZENOH_LOCATOR");
    if (argc != 2 || locator == nullptr) {
        std::fprintf(stderr, "usage: AIROXR_ZENOH_LOCATOR=... sim_link <robot>\n");
        return 2;
    }
    const char* robot = argv[1];
    ZenohTransport transport;
    if (!transport.open(locator)) {
        std::fprintf(stderr, "sim_link: cannot open Zenoh at %s\n", locator);
        return 1;
    }
    SimPwmOut lf(transport, robot, "left_fwd");
    SimPwmOut lr(transport, robot, "left_rev");
    SimPwmOut rf(transport, robot, "right_fwd");
    SimPwmOut rr(transport, robot, "right_rev");
    SimEncoder left(transport, robot, "left_enc");
    SimEncoder right(transport, robot, "right_enc");
    SimImu imu(transport, robot, "imu");
    CHECK(lf.open() && lr.open() && rf.open() && rr.open());
    CHECK(left.open() && right.open() && imu.open());

    // The simulator is running, so its devices become ready.
    CHECK(wait_ready(left, 5'000'000'000));
    CHECK(wait_ready(right, 1'000'000'000));
    CHECK(wait_ready(imu, 1'000'000'000));
    // For about its first second of simulated time the rover settles onto its
    // wheels and contact forces jolt the accelerometer (7.4 m/s^2 at 0.25 s,
    // in tolerance only from 1.07 s; within 0.001 of 9.81 for 30 s after
    // 1.2 s). A fixed wait after start-up sometimes read the jolt, so wait for
    // the simulator's own clock to pass 1.5 s.
    std::array<char, 64> imu_key{};
    CHECK(std::snprintf(imu_key.data(), imu_key.size(), "airoxr/sim/%s/imu", robot) > 0);
    CHECK(transport.subscribe(imu_key.data(), &on_imu_stamp, nullptr).has_value());
    CHECK(wait_sim_time(1'500'000'000, 10'000'000'000));
    auto at_rest = imu.read();
    CHECK(at_rest.has_value() && std::fabs(at_rest.value().accel.at(2) - 9.81) < 0.3);

    // Forward at 50 % for one second: both wheels turn forward (the motor's
    // no-load speed at 50 % is 10 rad/s, so expect several radians).
    const double l0 = position(left);
    const double r0 = position(right);
    CHECK(lr.set(kPeriod, 0) && rr.set(kPeriod, 0));
    CHECK(lf.set_permille(kPeriod, 500) && rf.set_permille(kPeriod, 500));
    pal::sleep_ns(1'000'000'000);
    const double dl = position(left) - l0;
    const double dr = position(right) - r0;
    std::printf("sim_link: wheels turned %.2f and %.2f rad in 1 s at 50 %%\n", dl, dr);
    CHECK(dl > 3.0 && dr > 3.0);
    CHECK(std::fabs(dl - dr) < 0.5);

    // Stop, and check the wheels stop.
    CHECK(lf.set(kPeriod, 0) && rf.set(kPeriod, 0));
    pal::sleep_ns(500'000'000);
    const double l1 = position(left);
    pal::sleep_ns(300'000'000);
    const double still = std::fabs(position(left) - l1);
    std::printf("sim_link: after stopping, the left wheel moved %.3f rad in 0.3 s\n", still);
    CHECK(still < 0.1);

    transport.close();
    return airoxr::test::finish("sim_link");
}
