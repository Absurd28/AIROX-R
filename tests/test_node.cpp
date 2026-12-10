// SPDX-License-Identifier: Apache-2.0
// Transport key matching, LoopbackTransport, and the Node API end to end over
// loopback: typed publish and subscribe, ROS 2 keys and tokens, act().
#include <array>
#include <cstring>

#include "airoxr/node.hpp"
#include "check.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

using airoxr::LoopbackTransport;
using airoxr::Node;
using StringMsg = std_msgs::msg::String;

void test_key_matches() {
    using airoxr::key_matches;
    CHECK(key_matches("a/b/c", "a/b/c"));
    CHECK(!key_matches("a/b/c", "a/b"));
    CHECK(!key_matches("a/b", "a/b/c"));
    CHECK(key_matches("a/*/c", "a/x/c"));
    CHECK(!key_matches("a/*/c", "a/x/y/c"));
    CHECK(key_matches("a/**", "a/x/y/c"));
    CHECK(key_matches("a/**", "a"));
    CHECK(key_matches("a/**/c", "a/c"));
    CHECK(key_matches("a/**/c", "a/x/y/c"));
    CHECK(!key_matches("a/**/c", "a/x/y/d"));
    CHECK(key_matches("@ros2_lv/0/**", "@ros2_lv/0/z/0/0/NN/%/%/n"));
    CHECK(!key_matches("", "a"));
    CHECK(!key_matches("a", ""));
    CHECK(!key_matches("ab", "a"));
}

struct Inbox {
    int count = 0;
    std::array<char, 64> last{};
};

void on_string(const StringMsg& msg, void* ctx) noexcept {
    auto* inbox = static_cast<Inbox*>(ctx);
    ++inbox->count;
    std::memcpy(inbox->last.data(), msg.data.data(), (msg.data.size() < 63) ? msg.data.size() : 63);
}

std::int64_t fixed_clock() noexcept {
    return 1800000000LL * 1000000000LL;
}

LoopbackTransport g_transport;
airoxr::ActionLog<8> g_log;

void test_node_pub_sub() {
    airoxr::Broker broker("talker", nullptr, g_log, fixed_clock);
    Node node("talker", g_transport, &broker, nullptr);
    CHECK(node.announce().has_value());

    Inbox inbox;
    CHECK(node.subscribe<StringMsg>("/chatter", on_string, &inbox).has_value());
    auto pub = node.advertise<StringMsg>("/chatter");
    CHECK(pub.has_value());
    if (!pub) {
        return;
    }
    auto& p = pub.value();
    CHECK_STREQ(p.key(),
                "0/chatter/std_msgs::msg::dds_::String_/"
                "RIHS01_df668c740482bbd48fb39d76a70dfd4bd59db1288021743503259e948f6b1a18");

    StringMsg msg{};
    // Short: the fixed-container Zephyr scenario holds 16 characters.
    CHECK(airoxr::msg_set(msg.data, "hello AIROX-R"));
    CHECK(p.publish(msg).has_value());
    CHECK(p.publish(msg).has_value());
    CHECK(inbox.count == 2);
    CHECK_STREQ(inbox.last.data(), "hello AIROX-R");
    CHECK(p.sequence() == 2);
    CHECK(p.gid() != airoxr::ros2::Gid{});
    CHECK(node.dropped() == 0);

    // Graph tokens: the node, its subscription (entity 1), its publisher (entity 2).
    CHECK(g_transport.token_count() == 3);
    CHECK_STREQ(g_transport.token(0), "@ros2_lv/0/a1b2c3d4/0/0/NN/%/%/talker");
    CHECK(std::strncmp(g_transport.token(1), "@ros2_lv/0/a1b2c3d4/0/1/MS/%/%/talker/%chatter/",
                       47) == 0);
    CHECK(std::strncmp(g_transport.token(2), "@ros2_lv/0/a1b2c3d4/0/2/MP/%/%/talker/%chatter/",
                       47) == 0);

    // Bytes that are not a String are dropped, not delivered.
    const std::array<std::uint8_t, 3> junk = {1, 2, 3};
    CHECK(g_transport.publish(p.key(), junk, {}).has_value());
    CHECK(inbox.count == 2);
    CHECK(node.dropped() == 1);

    // act() goes through the broker, which logs it.
    airoxr::ActionRequest read;
    read.action = "ReadImu";
    read.target = "imu/0";
    CHECK(node.act(read).decision == airoxr::Decision::kAllow);
    CHECK(g_log.size() == 1);

    CHECK(!node.advertise<StringMsg>("").has_value());
}

}  // namespace

AIROXR_TEST_MAIN(node) {
    test_key_matches();
    test_node_pub_sub();
    return airoxr::test::finish("test_node");
}
