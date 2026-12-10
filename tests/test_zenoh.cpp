// SPDX-License-Identifier: Apache-2.0
// ZenohTransport against a real Zenoh router (zenohd 1.10.2), started by
// tests/with_zenohd.sh, which passes its address in AIROXR_ZENOH_LOCATOR.
// Two transports, as two processes would: raw publish/subscribe with an
// attachment, then typed Node traffic with rmw_zenoh keys and attachments.
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include "airoxr/node.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "check.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

using airoxr::ZenohTransport;
using StringMsg = std_msgs::msg::String;

struct RawInbox {
    std::atomic<int> count{0};
    std::atomic<std::size_t> payload_size{0};
    std::atomic<std::size_t> attachment_size{0};
    std::atomic<std::uint8_t> first{0};
};

void on_raw(airoxr::Span<const std::uint8_t> payload, airoxr::Span<const std::uint8_t> attachment,
            void* ctx) noexcept {
    auto* inbox = static_cast<RawInbox*>(ctx);
    inbox->payload_size = payload.size();
    inbox->attachment_size = attachment.size();
    inbox->first = payload.empty() ? std::uint8_t{0} : payload[0];
    ++inbox->count;
}

struct Inbox {
    std::atomic<int> count{0};
    std::atomic<bool> text_ok{true};
};

void on_string(const StringMsg& msg, void* ctx) noexcept {
    auto* inbox = static_cast<Inbox*>(ctx);
    const char* want = "hello over zenoh";
    if (msg.data.size() != std::strlen(want) ||
        std::memcmp(msg.data.data(), want, msg.data.size()) != 0) {
        inbox->text_ok = false;
    }
    ++inbox->count;
}

// Wait up to 5 s for count to reach want.
template <typename Counter>
bool wait_for(const Counter& count, int want) {
    for (int i = 0; i < 500 && count.load() < want; ++i) {
        airoxr::pal::sleep_ns(10'000'000);
    }
    return count.load() >= want;
}

void test_not_open() {
    ZenohTransport t;
    const std::array<std::uint8_t, 1> one = {1};
    CHECK(!t.is_open());
    CHECK(!t.publish("airoxr/x", one, {}).has_value());
    CHECK(!t.subscribe("airoxr/x", on_raw, nullptr).has_value());
    CHECK(!t.declare_token("airoxr/x").has_value());
    // Nothing listens on port 1.
    CHECK(!t.open("tcp/127.0.0.1:1").has_value());
    CHECK(!t.is_open());
}

void test_raw(const char* locator) {
    ZenohTransport a;
    ZenohTransport b;
    CHECK(a.open(locator).has_value());
    CHECK(b.open(locator).has_value());
    CHECK(std::strlen(a.session_id()) > 0);
    CHECK(std::strcmp(a.session_id(), b.session_id()) != 0);

    RawInbox inbox;
    CHECK(b.subscribe("airoxr/test/**", on_raw, &inbox).has_value());
    CHECK(!b.subscribe("bad//key", on_raw, &inbox).has_value());
    airoxr::pal::sleep_ns(300'000'000);  // let the subscription reach the router

    const std::array<std::uint8_t, 5> payload = {7, 1, 2, 3, 4};
    const std::array<std::uint8_t, 33> attachment{};
    for (int i = 0; i < 3; ++i) {
        CHECK(a.publish("airoxr/test/raw", payload, attachment).has_value());
    }
    CHECK(wait_for(inbox.count, 3));
    CHECK(inbox.payload_size == 5);
    CHECK(inbox.attachment_size == 33);
    CHECK(inbox.first == 7);
    CHECK(a.declare_token("@ros2_lv/0/test/0/0/NN/%/%/raw").has_value());

    const std::array<std::uint8_t, CONFIG_AIROXR_TRANSPORT_MTU + 1> big{};
    CHECK(!a.publish("airoxr/test/raw", big, {}).has_value());

    a.close();
    a.close();
    CHECK(!a.is_open());
}

void test_nodes(const char* locator) {
    ZenohTransport ta;
    ZenohTransport tb;
    CHECK(ta.open(locator).has_value());
    CHECK(tb.open(locator).has_value());
    airoxr::Node talker("talker", ta, nullptr, nullptr);
    airoxr::Node listener("listener", tb, nullptr, nullptr);
    CHECK(talker.announce().has_value());
    CHECK(listener.announce().has_value());

    Inbox inbox;
    CHECK(listener.subscribe<StringMsg>("/chatter", on_string, &inbox).has_value());
    auto pub = talker.advertise<StringMsg>("/chatter");
    CHECK(pub.has_value());
    if (!pub) {
        return;
    }
    airoxr::pal::sleep_ns(300'000'000);

    StringMsg msg{};
    CHECK(airoxr::msg_set(msg.data, "hello over zenoh"));
    for (int i = 0; i < 10; ++i) {
        CHECK(pub.value().publish(msg).has_value());
        airoxr::pal::sleep_ns(10'000'000);
    }
    CHECK(wait_for(inbox.count, 10));
    CHECK(inbox.count == 10);
    CHECK(inbox.text_ok);
    CHECK(listener.dropped() == 0);
}

}  // namespace

AIROXR_TEST_MAIN(zenoh) {
    test_not_open();
    const char* locator = std::getenv("AIROXR_ZENOH_LOCATOR");
    CHECK(locator != nullptr);
    if (locator != nullptr) {
        test_raw(locator);
        test_nodes(locator);
    }
    return airoxr::test::finish("test_zenoh");
}
