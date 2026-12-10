// SPDX-License-Identifier: Apache-2.0
// ping_zephyr: sends 10 pings to pong_linux through a Zenoh router and counts
// the matching pongs, then publishes std_msgs/String on /chatter twice a
// second, for stock ROS 2 nodes (rmw_zenoh_cpp) to receive.
//
// Prints "ping_zephyr: PASS 10/10" or "ping_zephyr: FAIL n/10" for
// tests/integration/two_tier.sh.
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <array>
#include <atomic>
#include <cstdio>

#include "airoxr/node.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "airoxr_msgs/msg/ping.hpp"
#include "airoxr_msgs/msg/pong.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

using airoxr_msgs::msg::Ping;
using airoxr_msgs::msg::Pong;
using StringMsg = std_msgs::msg::String;

constexpr unsigned kPings = 10;

std::array<std::atomic<bool>, kPings> g_seen{};
std::atomic<unsigned> g_pongs{0};
std::atomic<unsigned> g_mismatched{0};
std::array<std::int64_t, kPings> g_sent_ns{};

void on_pong(const Pong& pong, void* /*ctx*/) noexcept {
    if (pong.seq < 1 || pong.seq > kPings || pong.ping_sent_ns != g_sent_ns.at(pong.seq - 1)) {
        ++g_mismatched;
        return;
    }
    if (!g_seen.at(pong.seq - 1).exchange(true)) {
        ++g_pongs;
        printk("ping_zephyr: pong %u\n", static_cast<unsigned>(pong.seq));
    }
}

airoxr::ZenohTransport g_transport;

}  // namespace

int main() {
    printk("ping_zephyr: AIROX-R on Zephyr, connecting to %s\n", CONFIG_AIROXR_ZENOH_LOCATOR);
    bool open = false;
    for (int attempt = 0; attempt < 30 && !open; ++attempt) {
        open = g_transport.open(CONFIG_AIROXR_ZENOH_LOCATOR).has_value();
        if (!open) {
            k_sleep(K_SECONDS(1));
        }
    }
    if (!open) {
        printk("ping_zephyr: FAIL cannot connect\n");
        return 1;
    }

    airoxr::Node node("ping_zephyr", g_transport, nullptr, nullptr);
    auto ping_pub = node.advertise<Ping>("airoxr/ping");
    auto chatter = node.advertise<StringMsg>("/chatter");
    if (!node.announce() || !ping_pub || !chatter ||
        !node.subscribe<Pong>("airoxr/pong", on_pong, nullptr)) {
        printk("ping_zephyr: FAIL cannot set up the node\n");
        return 1;
    }
    printk("ping_zephyr: connected, session %s\n", g_transport.session_id());
    k_sleep(K_MSEC(500));  // let the subscription reach the router

    for (unsigned seq = 1; seq <= kPings; ++seq) {
        Ping ping{};
        ping.seq = seq;
        ping.sent_ns = airoxr::pal::monotonic_ns();
        g_sent_ns.at(seq - 1) = ping.sent_ns;
        (void)airoxr::msg_set(ping.sender, "ping_zephyr");
        if (!ping_pub.value().publish(ping)) {
            printk("ping_zephyr: publish of ping %u failed\n", seq);
        }
        k_sleep(K_MSEC(200));
    }
    for (int i = 0; i < 50 && g_pongs.load() < kPings; ++i) {
        k_sleep(K_MSEC(100));
    }
    printk("ping_zephyr: %s %u/%u (mismatched %u)\n", (g_pongs.load() == kPings) ? "PASS" : "FAIL",
           g_pongs.load(), kPings, g_mismatched.load());

    // Keep talking, for ROS 2 tools (ros2 topic echo /chatter).
    for (unsigned n = 1;; ++n) {
        StringMsg msg{};
        std::array<char, 64> text{};
        (void)std::snprintf(text.data(), text.size(), "Hello from AIROX-R on Zephyr: %u", n);
        (void)airoxr::msg_set(msg.data, text.data());
        (void)chatter.value().publish(msg);
        k_sleep(K_MSEC(500));
    }
    return 0;
}
