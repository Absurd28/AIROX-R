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
#include "geometry_msgs/msg/twist.hpp"
#include "std_msgs/msg/bool.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

airoxr::ZenohTransport g_transport;

int usage() {
    std::fprintf(stderr,
                 "usage: teleop_cli arm TOKEN_HEX | disarm | drive V W SECONDS | fault TEXT\n"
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
