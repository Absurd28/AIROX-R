// SPDX-License-Identifier: Apache-2.0
// Helper for tests/check_cdr_against_rosbags.py (host only).
//
//   msg_golden encode KEY       print the sample as hex CDR
//   msg_golden check  KEY HEX   decode HEX; exit 0 if it equals the sample
//
// KEY: all_types, action_record, imu, joint_state, twist, diagnostics or bool.
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "airoxr/cdr.hpp"
#include "sample_msgs.hpp"

namespace {

std::uint8_t g_buf[4096];

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

template <typename Msg>
int encode() {
    Msg m;
    if (!airoxr::test::fill_sample(m)) {
        std::fprintf(stderr, "sample does not fit\n");
        return 2;
    }
    const auto size = airoxr::serialize(m, g_buf, sizeof(g_buf));
    if (!size) {
        std::fprintf(stderr, "encode failed: %s\n", airoxr::to_string(size.error()));
        return 1;
    }
    for (std::size_t i = 0; i < size.value(); ++i) {
        std::printf("%02x", static_cast<unsigned>(g_buf[i]));
    }
    std::printf("\n");
    return 0;
}

template <typename Msg>
int check(const char* hex) {
    const std::size_t len = std::strlen(hex);
    if (len % 2 != 0 || len / 2 > sizeof(g_buf)) {
        std::fprintf(stderr, "bad hex input\n");
        return 2;
    }
    for (std::size_t i = 0; i < len / 2; ++i) {
        const int hi = hex_value(hex[2 * i]);
        const int lo = hex_value(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            std::fprintf(stderr, "bad hex input\n");
            return 2;
        }
        g_buf[i] = static_cast<std::uint8_t>(hi * 16 + lo);
    }
    Msg decoded;
    const auto r = airoxr::deserialize(g_buf, len / 2, decoded);
    if (!r) {
        std::fprintf(stderr, "decode failed: %s\n", airoxr::to_string(r.error()));
        return 1;
    }
    Msg expected;
    (void)airoxr::test::fill_sample(expected);
    if (!(decoded == expected)) {
        std::fprintf(stderr, "decoded message differs from the sample\n");
        return 1;
    }
    std::printf("equal\n");
    return 0;
}

template <typename Msg>
int run(bool is_encode, const char* hex) {
    return is_encode ? encode<Msg>() : check<Msg>(hex);
}

int usage() {
    std::fprintf(stderr,
                 "usage: msg_golden encode|check "
                 "all_types|action_record|imu|joint_state|twist|diagnostics|bool [HEX]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        return usage();
    }
    const bool is_encode = std::strcmp(argv[1], "encode") == 0;
    const bool is_check = std::strcmp(argv[1], "check") == 0 && argc == 4;
    if (!is_encode && !is_check) {
        return usage();
    }
    const char* key = argv[2];
    const char* hex = is_check ? argv[3] : nullptr;
    if (std::strcmp(key, "all_types") == 0) {
        return run<airoxr_test_msgs::msg::AllTypes>(is_encode, hex);
    }
    if (std::strcmp(key, "action_record") == 0) {
        return run<airoxr_msgs::msg::ActionRecord>(is_encode, hex);
    }
    if (std::strcmp(key, "imu") == 0) {
        return run<sensor_msgs::msg::Imu>(is_encode, hex);
    }
    if (std::strcmp(key, "joint_state") == 0) {
        return run<sensor_msgs::msg::JointState>(is_encode, hex);
    }
    if (std::strcmp(key, "twist") == 0) {
        return run<geometry_msgs::msg::Twist>(is_encode, hex);
    }
    if (std::strcmp(key, "odometry") == 0) {
        return run<nav_msgs::msg::Odometry>(is_encode, hex);
    }
    if (std::strcmp(key, "diagnostics") == 0) {
        return run<diagnostic_msgs::msg::DiagnosticArray>(is_encode, hex);
    }
    if (std::strcmp(key, "bool") == 0) {
        return run<std_msgs::msg::Bool>(is_encode, hex);
    }
    return usage();
}
