// SPDX-License-Identifier: Apache-2.0
// pong_linux: answers pings. Connects to the Zenoh router given as the first
// argument (or AIROXR_ZENOH_LOCATOR, or the Kconfig default), and exits after
// the number of pongs given as the second argument (0 or none: run forever).
//
// Subscription callbacks run on the transport's receive thread, so pings are
// queued there and answered from main().
#include <array>
#include <cstdio>
#include <cstdlib>

#include "airoxr/node.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "airoxr_msgs/msg/ping.hpp"
#include "airoxr_msgs/msg/pong.hpp"

namespace {

using airoxr_msgs::msg::Ping;
using airoxr_msgs::msg::Pong;

struct Queue {
    airoxr::pal::Mutex mutex;
    std::array<Ping, 16> items{};
    std::size_t head = 0;
    std::size_t count = 0;
    unsigned overflow = 0;
};

void on_ping(const Ping& ping, void* ctx) noexcept {
    auto* q = static_cast<Queue*>(ctx);
    const airoxr::pal::LockGuard lock(q->mutex);
    if (q->count == q->items.size()) {
        ++q->overflow;
        return;
    }
    q->items.at((q->head + q->count) % q->items.size()) = ping;
    ++q->count;
}

bool pop(Queue& q, Ping& out) {
    const airoxr::pal::LockGuard lock(q.mutex);
    if (q.count == 0) {
        return false;
    }
    out = q.items.at(q.head);
    q.head = (q.head + 1) % q.items.size();
    --q.count;
    return true;
}

airoxr::ZenohTransport g_transport;
Queue g_queue;

}  // namespace

int main(int argc, char** argv) {
    const char* env = std::getenv("AIROXR_ZENOH_LOCATOR");
    const char* locator =
        (argc > 1) ? argv[1] : ((env != nullptr) ? env : CONFIG_AIROXR_ZENOH_LOCATOR);
    const long limit = (argc > 2) ? std::strtol(argv[2], nullptr, 10) : 0;

    if (!g_transport.open(locator)) {
        std::fprintf(stderr, "pong_linux: cannot connect to %s\n", locator);
        return 1;
    }
    airoxr::Node node("pong_linux", g_transport, nullptr, nullptr);
    auto pub = node.advertise<Pong>("airoxr/pong");
    if (!node.announce() || !pub || !node.subscribe<Ping>("airoxr/ping", on_ping, &g_queue)) {
        std::fprintf(stderr, "pong_linux: cannot set up the node\n");
        return 1;
    }
    std::printf("pong_linux: ready on %s (session %s)\n", locator, g_transport.session_id());
    std::fflush(stdout);

    long answered = 0;
    while (limit == 0 || answered < limit) {
        Ping ping{};
        if (!pop(g_queue, ping)) {
            airoxr::pal::sleep_ns(1'000'000);
            continue;
        }
        Pong pong{};
        pong.seq = ping.seq;
        pong.ping_sent_ns = ping.sent_ns;
        (void)airoxr::msg_set(pong.responder, "pong_linux");
        if (!pub.value().publish(pong)) {
            std::fprintf(stderr, "pong_linux: publish failed\n");
            return 1;
        }
        ++answered;
        std::printf("pong_linux: pong %u\n", static_cast<unsigned>(pong.seq));
        std::fflush(stdout);
    }
    g_transport.close();
    return 0;
}
