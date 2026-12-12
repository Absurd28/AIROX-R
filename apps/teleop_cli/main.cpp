// SPDX-License-Identifier: Apache-2.0
// teleop_cli: an operator's console for apps/base_controller, over Core.
//
//   teleop_cli arm TOKEN_HEX          arm with a signed confirmation
//                                     (scripts/airoxr-token.py sign --action base/arm --target
//                                     base)
//   teleop_cli disarm
//   teleop_cli drive V W SECONDS      send /cmd_vel (V m/s, W rad/s) at 10 Hz for SECONDS
//   teleop_cli fault TEXT             send TEXT on /base/fault (e.g. stall_ms=300)
//
// and for apps/navigator (each waits up to 120 s for the goal to finish and
// exits 0 only if it arrived):
//   teleop_cli goto X Y [SPEED [LABEL]]   drive to (X, Y) m in the odometry frame
//   teleop_cli move D [SPEED]             drive D m straight (negative: backwards)
//   teleop_cli turn DEG [RATE]            turn DEG degrees in place (positive: left)
//   teleop_cli cancel                     stop the goal in progress
//
// and for apps/nano_node (Nano Lite):
//   teleop_cli nano-arm TOKEN_HEX     arm (--action nano/arm --target nano)
//   teleop_cli nano-disarm
//   teleop_cli led on|off             send /nano/led
//
// The router comes from AIROXR_ZENOH_LOCATOR, or the Kconfig default.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/cdr.hpp"
#include "airoxr/node.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "airoxr_msgs/msg/arm_request.hpp"
#include "airoxr_msgs/msg/nav_goal.hpp"
#include "airoxr_msgs/msg/nav_status.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "std_msgs/msg/bool.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

airoxr::ZenohTransport g_transport;

int usage() {
    std::fprintf(stderr,
                 "usage: teleop_cli arm TOKEN_HEX | disarm | drive V W SECONDS | fault TEXT\n"
                 "       teleop_cli goto X Y [SPEED [LABEL]] | move D [SPEED] | turn DEG [RATE]"
                 " | cancel\n"
                 "       teleop_cli nano-arm TOKEN_HEX | nano-disarm | led on|off\n");
    return 2;
}

bool from_hex(const char* hex, std::uint8_t* out, std::size_t cap, std::size_t& len) {
    const std::size_t n = std::strlen(hex);
    if (n % 2 != 0 || n / 2 > cap) {
        return false;
    }
    for (std::size_t i = 0; i < n / 2; ++i) {
        std::array<char, 3> byte = {hex[2 * i], hex[2 * i + 1], '\0'};
        char* end = nullptr;
        const unsigned long v = std::strtoul(byte.data(), &end, 16);
        if (end != byte.data() + 2) {
            return false;
        }
        out[i] = static_cast<std::uint8_t>(v);
    }
    len = n / 2;
    return true;
}

template <typename T>
bool send(airoxr::Node& node, const char* topic, const T& msg) {
    auto pub = node.advertise<T>(topic);
    if (!pub) {
        return false;
    }
    // Give the router a moment to propagate a new publisher's declaration.
    airoxr::pal::sleep_ns(300'000'000);
    const bool ok = pub.value().publish(msg).has_value();
    airoxr::pal::sleep_ns(300'000'000);
    return ok;
}

using airoxr_msgs::msg::NavGoal;
using airoxr_msgs::msg::NavStatus;

struct NavWait {
    std::array<char, 33> id{};
    NavStatus last{};
    bool done = false;
};

void on_nav_status(const NavStatus& s, void* ctx) noexcept {
    auto* w = static_cast<NavWait*>(ctx);
    const std::size_t n = std::strlen(w->id.data());
    if (w->done || s.id.size() != n || std::memcmp(s.id.data(), w->id.data(), n) != 0) {
        return;
    }
    w->last = s;
    w->done = s.state != NavStatus::DRIVING;
}

/// goto, move, turn: send a goal, wait for it to finish. 0 if it arrived.
int nav_goal(airoxr::Node& node, int argc, char** argv) {
    constexpr double kPi = 3.14159265358979323846;
    const char* cmd = argv[1];
    NavGoal g{};
    g.origin = 1;  // ActionRecord::ORIGIN_OPERATOR
    if (std::strcmp(cmd, "goto") == 0 && argc >= 4 && argc <= 6) {
        g.kind = NavGoal::GOTO;
        g.x = std::strtod(argv[2], nullptr);
        g.y = std::strtod(argv[3], nullptr);
        g.speed = argc >= 5 ? std::strtod(argv[4], nullptr) : 0.0;
        if (argc == 6 && !airoxr::msg_set(g.label, argv[5])) {
            return usage();
        }
    } else if (std::strcmp(cmd, "move") == 0 && (argc == 3 || argc == 4)) {
        g.kind = NavGoal::MOVE;
        g.distance = std::strtod(argv[2], nullptr);
        g.speed = argc == 4 ? std::strtod(argv[3], nullptr) : 0.0;
    } else if (std::strcmp(cmd, "turn") == 0 && (argc == 3 || argc == 4)) {
        g.kind = NavGoal::TURN;
        g.angle = std::strtod(argv[2], nullptr) * kPi / 180.0;
        g.speed = argc == 4 ? std::strtod(argv[3], nullptr) : 0.0;
    } else {
        return usage();
    }
    static NavWait wait;
    (void)std::snprintf(wait.id.data(), wait.id.size(), "cli-%lld",  // NOLINT
                        static_cast<long long>(airoxr::pal::monotonic_ns() % 1000000007));
    if (!airoxr::msg_set(g.id, wait.id.data()) ||
        !node.subscribe<NavStatus>("/nav/status", &on_nav_status, &wait) ||
        !send(node, "/nav/goal", g)) {
        std::fprintf(stderr, "teleop_cli: %s failed to send\n", cmd);
        return 1;
    }
    for (int i = 0; i < 1200 && !wait.done; ++i) {
        airoxr::pal::sleep_ns(100'000'000);
    }
    static constexpr std::array<const char*, 5> kNames = {"idle", "driving", "arrived", "failed",
                                                          "cancelled"};
    const NavStatus& s = wait.last;
    if (!wait.done) {
        std::printf("teleop_cli: %s %s: no result within 120 s\n", cmd, wait.id.data());
        return 1;
    }
    std::printf("teleop_cli: %s %s: %s, %.3f left%s%.*s\n", cmd, wait.id.data(),
                s.state < kNames.size() ? kNames.at(s.state) : "?", s.remaining,
                s.reason.size() != 0 ? ", " : "", static_cast<int>(s.reason.size()),
                s.reason.data());
    return s.state == NavStatus::ARRIVED ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        return usage();
    }
    const char* env = std::getenv("AIROXR_ZENOH_LOCATOR");
    const char* locator = (env != nullptr) ? env : CONFIG_AIROXR_ZENOH_LOCATOR;
    if (!g_transport.open(locator)) {
        std::fprintf(stderr, "teleop_cli: cannot connect to %s\n", locator);
        return 1;
    }
    airoxr::Node node("teleop_cli", g_transport, nullptr, nullptr);
    const char* cmd = argv[1];
    bool ok = false;
    if (std::strcmp(cmd, "goto") == 0 || std::strcmp(cmd, "move") == 0 ||
        std::strcmp(cmd, "turn") == 0) {
        const int rc = nav_goal(node, argc, argv);
        g_transport.close();
        return rc;
    }

    const bool nano = std::strncmp(cmd, "nano-", 5) == 0;
    if (nano) {
        cmd += 5;  // nano-arm, nano-disarm: the same requests on /nano/arm
    }
    const char* arm_topic = nano ? "/nano/arm" : "/base/arm";
    if (std::strcmp(cmd, "arm") == 0 && argc == 3) {
        std::array<std::uint8_t, 320> bytes{};
        std::size_t len = 0;
        airoxr_msgs::msg::ArmRequest req{};
        req.arm = true;
        if (!from_hex(argv[2], bytes.data(), bytes.size(), len) ||
            !airoxr::deserialize(bytes.data(), len, req.confirmation)) {
            std::fprintf(stderr, "teleop_cli: not a signed confirmation\n");
            return 2;
        }
        ok = send(node, arm_topic, req);
    } else if (std::strcmp(cmd, "disarm") == 0 && argc == 2) {
        airoxr_msgs::msg::ArmRequest req{};
        req.arm = false;
        ok = send(node, arm_topic, req);
    } else if (!nano && std::strcmp(cmd, "led") == 0 && argc == 3 &&
               (std::strcmp(argv[2], "on") == 0 || std::strcmp(argv[2], "off") == 0)) {
        std_msgs::msg::Bool msg{};
        msg.data = std::strcmp(argv[2], "on") == 0;
        ok = send(node, "/nano/led", msg);
    } else if (nano) {
        g_transport.close();
        return usage();
    } else if (std::strcmp(cmd, "cancel") == 0 && argc == 2) {
        std_msgs::msg::String msg{};
        ok = airoxr::msg_set(msg.data, "teleop_cli") && send(node, "/nav/cancel", msg);
    } else if (std::strcmp(cmd, "fault") == 0 && argc == 3) {
        std_msgs::msg::String msg{};
        ok = airoxr::msg_set(msg.data, argv[2]) && send(node, "/base/fault", msg);
    } else if (std::strcmp(cmd, "drive") == 0 && argc == 5) {
        geometry_msgs::msg::Twist t{};
        t.linear.x = std::strtod(argv[2], nullptr);
        t.angular.z = std::strtod(argv[3], nullptr);
        const double seconds = std::strtod(argv[4], nullptr);
        auto pub = node.advertise<geometry_msgs::msg::Twist>("/cmd_vel");
        ok = pub.has_value();
        if (ok) {
            airoxr::pal::sleep_ns(300'000'000);
            const std::int64_t start = airoxr::pal::monotonic_ns();
            const auto end = start + static_cast<std::int64_t>(seconds * 1e9);
            while (ok && airoxr::pal::monotonic_ns() < end) {
                ok = pub.value().publish(t).has_value();
                airoxr::pal::sleep_ns(100'000'000);
            }
        }
    } else {
        g_transport.close();
        return usage();
    }
    g_transport.close();
    if (!ok) {
        std::fprintf(stderr, "teleop_cli: %s failed\n", cmd);
        return 1;
    }
    std::printf("teleop_cli: %s sent\n", cmd);
    return 0;
}
