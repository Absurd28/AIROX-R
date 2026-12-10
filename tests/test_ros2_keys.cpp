// SPDX-License-Identifier: Apache-2.0
// rmw_zenoh keys, attachments and liveliness tokens, against values built by
// hand from rmw_zenoh's source (lyrical branch) and its published examples.
#include <array>

#include "airoxr/ros2_keys.hpp"
#include "check.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

namespace ros2 = airoxr::ros2;
using StringMsg = std_msgs::msg::String;

void test_topic_key() {
    ros2::Key key;
    CHECK(ros2::topic_key(key, 0, "/chatter", StringMsg::kDdsTypeName, StringMsg::kTypeHash));
    // The key a stock ROS 2 talker uses for /chatter (rmw_zenoh design doc).
    CHECK_STREQ(key.c_str(),
                "0/chatter/std_msgs::msg::dds_::String_/"
                "RIHS01_df668c740482bbd48fb39d76a70dfd4bd59db1288021743503259e948f6b1a18");

    CHECK(ros2::topic_key(key, 42, "/robot/cmd_vel/", "geometry_msgs::msg::dds_::Twist_",
                          "RIHS01_x"));
    CHECK_STREQ(key.c_str(), "42/robot/cmd_vel/geometry_msgs::msg::dds_::Twist_/RIHS01_x");
    CHECK(ros2::topic_key(key, 0, "airoxr/ping", "a", "b"));
    CHECK_STREQ(key.c_str(), "0/airoxr/ping/a/b");

    CHECK(!ros2::topic_key(key, 0, "", "a", "b"));
    CHECK(!ros2::topic_key(key, 0, nullptr, "a", "b"));
    std::array<char, 400> long_topic{};
    long_topic.fill('t');
    long_topic.back() = '\0';
    CHECK(!ros2::topic_key(key, 0, long_topic.data(), "a", "b"));
}

void test_attachment() {
    ros2::Gid gid{};
    for (std::size_t i = 0; i < gid.size(); ++i) {
        gid.at(i) = static_cast<std::uint8_t>(0xA0 + i);
    }
    const ros2::Attachment a = ros2::make_attachment(0x0102030405060708LL, -2, gid);
    CHECK(a.size() == 33);
    // int64 little-endian, then int64, then the GID's length (16) and bytes.
    CHECK(a[0] == 0x08 && a[7] == 0x01);
    CHECK(a[8] == 0xFE && a[15] == 0xFF);
    CHECK(a[16] == 16);
    CHECK(a[17] == 0xA0 && a[32] == 0xAF);

    ros2::AttachmentInfo info;
    CHECK(ros2::parse_attachment(a, info));
    CHECK(info.sequence == 0x0102030405060708LL && info.timestamp_ns == -2 && info.gid == gid);

    ros2::Attachment bad = a;
    bad[16] = 24;  // Humble-era 24-byte GIDs are not this format
    CHECK(!ros2::parse_attachment(bad, info));
    CHECK(!ros2::parse_attachment(airoxr::Span<const std::uint8_t>(a.data(), 32), info));
}

void test_liveliness_tokens() {
    ros2::NodeId node;
    node.domain = 0;
    node.zid = "a1b2c3d4";
    node.nid = 0;
    node.name = "talker";
    ros2::Key key;
    CHECK(ros2::node_token(key, node));
    CHECK_STREQ(key.c_str(), "@ros2_lv/0/a1b2c3d4/0/0/NN/%/%/talker");

    CHECK(ros2::endpoint_token(key, node, 3, ros2::EndpointKind::kPublisher, "/chatter",
                               StringMsg::kDdsTypeName, StringMsg::kTypeHash));
    CHECK_STREQ(key.c_str(),
                "@ros2_lv/0/a1b2c3d4/0/3/MP/%/%/talker/%chatter/std_msgs::msg::dds_::String_/"
                "RIHS01_df668c740482bbd48fb39d76a70dfd4bd59db1288021743503259e948f6b1a18/"
                "::,10:,:,:,,");

    node.ns = "/robot1";
    CHECK(
        ros2::endpoint_token(key, node, 4, ros2::EndpointKind::kSubscription, "/a/b", "T", "H", 7));
    CHECK_STREQ(key.c_str(), "@ros2_lv/0/a1b2c3d4/0/4/MS/%/%robot1/talker/%a%b/T/H/::,7:,:,:,,");
    CHECK(ros2::endpoint_token(key, node, 5, ros2::EndpointKind::kPublisher, "/t", "T", "H", 42));
    CHECK_STREQ(key.c_str(), "@ros2_lv/0/a1b2c3d4/0/5/MP/%/%robot1/talker/%t/T/H/::,:,:,:,,");

    node.name = "";
    CHECK(!ros2::node_token(key, node));
}

}  // namespace

AIROXR_TEST_MAIN(ros2_keys) {
    test_topic_key();
    test_attachment();
    test_liveliness_tokens();
    return airoxr::test::finish("test_ros2_keys");
}
