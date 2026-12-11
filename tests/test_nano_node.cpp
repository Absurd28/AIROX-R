// SPDX-License-Identifier: Apache-2.0
// apps/nano_node over the loopback transport: the entity check, arming by
// token, the LED through the broker with read-back, and /diagnostics.
#include <array>
#include <cstring>
#include <optional>

#include "../apps/nano_node/src/nano_node.hpp"
#include "airoxr/broker.hpp"
#include "airoxr/hal.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/token.hpp"
#include "airoxr/transport.hpp"
#include "check.hpp"
#include "crypto_helpers.hpp"

using namespace airoxr;
using airoxr::nano::NanoNode;
using airoxr::test::kSecond;
using airoxr::test::TestSigner;

namespace {

class FakeLed final : public hal::GpioPin {
  public:
    [[nodiscard]] bool ready() const noexcept override { return is_ready; }
    Status<hal::HalError> configure(hal::GpioMode) noexcept override { return Ok{}; }
    Status<hal::HalError> set(bool active) noexcept override {
        level = active && !stuck_off;
        ++writes;
        return Ok{};
    }
    Result<bool, hal::HalError> get() noexcept override { return level; }
    bool is_ready = true;
    bool stuck_off = false;  // a broken LED driver: writes have no effect
    bool level = true;       // not what start() leaves it at
    int writes = 0;
};

template <typename S>
bool text_is(const S& s, const char* text) {
    return s.size() == std::strlen(text) && std::memcmp(s.data(), text, s.size()) == 0;
}

void fake_health(nano::Health& h, void*) noexcept {
    h.uptime_s = 42;
    h.free_heap = 9120;
    h.largest_block = 4800;  // below the 5000 warning level
    h.boots = 3;
    h.requests = 7;
    h.relay = "up";
}

struct Rig {
    LoopbackTransport transport;
    ActionLog<64> log;
    TestSigner op{9, 1};
    std::array<TrustedKey, 1> keys{};
    std::array<NonceSlot, 8> nonces{};
    TokenVerifier verifier{Span<const TrustedKey>(keys), Span<NonceSlot>(nonces)};
    Broker broker{"nano_lite", &verifier, log, &pal::wall_ns};
    Node node{"nano_lite", transport, &broker, nullptr};
    Node operator_node{"teleop", transport, nullptr, nullptr};
    FakeLed led;
    hal::Registry reg;
    nano::Config config;
    std::optional<NanoNode> nn;
    std::uint8_t nonce = 1;
    std::optional<Publisher<airoxr_msgs::msg::ArmRequest>> arm_pub;
    std::optional<Publisher<std_msgs::msg::Bool>> led_pub;
    diagnostic_msgs::msg::DiagnosticArray heard{};
    int heard_count = 0;

    explicit Rig(bool with_led = true) {
        keys.at(0) = op.trusted();
        if (with_led) {
            CHECK(reg.add("led", led).has_value());
        }
        config.hardware_id = "test-board";
        config.health = &fake_health;
        nn.emplace(node, reg, log, config);
        auto a = operator_node.advertise<airoxr_msgs::msg::ArmRequest>("/nano/arm");
        auto l = operator_node.advertise<std_msgs::msg::Bool>("/nano/led");
        CHECK(a.has_value() && l.has_value());
        if (a.has_value() && l.has_value()) {
            arm_pub.emplace(a.value());
            led_pub.emplace(l.value());
        }
        CHECK(operator_node
                  .subscribe<diagnostic_msgs::msg::DiagnosticArray>("/diagnostics", &Rig::on_diag,
                                                                    this)
                  .has_value());
    }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    static void on_diag(const diagnostic_msgs::msg::DiagnosticArray& m, void* self) noexcept {
        auto* r = static_cast<Rig*>(self);
        r->heard = m;
        ++r->heard_count;
    }

    airoxr_msgs::msg::ArmRequest signed_arm(const char* action, std::int64_t expiry) {
        airoxr_msgs::msg::ArmRequest req{};
        req.arm = true;
        req.confirmation.token = op.token(action, "nano", nonce++, expiry);
        std::array<std::uint8_t, 256> bytes{};
        const auto n = serialize(req.confirmation.token, bytes.data(), bytes.size());
        CHECK(n.has_value());
        if (n.has_value()) {
            crypto_ed25519_sign(req.confirmation.signature.data(), op.secret.data(), bytes.data(),
                                n.value());
        }
        return req;
    }
    void send_arm(const airoxr_msgs::msg::ArmRequest& req) {
        CHECK(arm_pub && arm_pub->publish(req).has_value());
    }
    void set_led(bool on) {
        std_msgs::msg::Bool b{};
        b.data = on;
        CHECK(led_pub && led_pub->publish(b).has_value());
    }
    bool logged(const char* action, const char* reason) const {
        for (std::size_t i = 0; i < log.size(); ++i) {
            if (text_is(log.at(i).action, action) && text_is(log.at(i).reason, reason)) {
                return true;
            }
        }
        return false;
    }
    const char* value(const char* key) const {
        static std::array<char, 32> out{};
        if (heard.status.size() != 1) {
            return "";
        }
        for (const auto& kv : heard.status[0].values) {
            if (text_is(kv.key, key)) {
                const std::size_t n = std::min(kv.value.size(), out.size() - 1);
                std::memcpy(out.data(), kv.value.data(), n);
                out.at(n) = '\0';
                return out.data();
            }
        }
        return "";
    }
};

void test_entity_check() {
    Rig missing(false);
    CHECK(!missing.nn->start(nullptr).has_value());
    CHECK(missing.logged("nano/start", "not-found:led"));

    Rig not_ready;
    not_ready.led.is_ready = false;
    CHECK(!not_ready.nn->start(nullptr).has_value());
    CHECK(not_ready.logged("nano/start", "not-ready:led"));
    CHECK(not_ready.led.writes == 0);  // nothing driven
}

void test_led_needs_arming() {
    Rig rig;
    CHECK(rig.nn->start(nullptr).has_value());
    CHECK(rig.led.level == false);  // start() turns it off and reads it back
    CHECK(rig.nn->led().has_value() && !*rig.nn->led());
    const int writes = rig.led.writes;

    rig.set_led(true);  // disarmed: refused, logged, not driven
    CHECK(rig.led.writes == writes);
    CHECK(rig.nn->counters().led_refused == 1);
    CHECK(rig.logged("nano/led-on", "not-armed"));

    // Bad tokens: wrong action, expired, then a replay of a good one.
    rig.send_arm(rig.signed_arm("base/arm", pal::wall_ns() + 60 * kSecond));
    CHECK(!rig.nn->armed());
    rig.send_arm(rig.signed_arm("nano/arm", pal::wall_ns() - kSecond));
    CHECK(!rig.nn->armed());
    const auto good = rig.signed_arm("nano/arm", pal::wall_ns() + 60 * kSecond);
    rig.send_arm(good);
    CHECK(rig.nn->armed());
    airoxr_msgs::msg::ArmRequest off{};
    rig.send_arm(off);  // disarm
    CHECK(!rig.nn->armed());
    rig.send_arm(good);  // replayed: refused
    CHECK(!rig.nn->armed());
    CHECK(rig.logged("nano/disarm", "none"));

    rig.send_arm(rig.signed_arm("nano/arm", pal::wall_ns() + 60 * kSecond));
    CHECK(rig.nn->armed());
    rig.set_led(true);
    CHECK(rig.led.level == true);
    CHECK(rig.nn->led().has_value() && *rig.nn->led());
    CHECK(rig.nn->counters().led_allowed == 1);
    rig.set_led(false);
    CHECK(rig.led.level == false);
    CHECK(rig.nn->led().has_value() && !*rig.nn->led());

    // Read-back catches an LED that does not follow.
    rig.led.stuck_off = true;
    rig.set_led(true);
    CHECK(rig.nn->counters().readback_errors == 1);
    CHECK(rig.logged("health/led", "readback-mismatch"));
    CHECK(rig.nn->led().has_value() && !*rig.nn->led());
    CHECK(rig.log.verify().has_value());
}

void test_diagnostics() {
    Rig rig;
    CHECK(rig.nn->start(nullptr).has_value());
    rig.nn->publish_diagnostics();
    CHECK(rig.heard_count == 1);
    CHECK(rig.nn->counters().published == 1);
    CHECK(rig.heard.status.size() == 1);
    if (rig.heard.status.size() == 1) {
        const auto& s = rig.heard.status[0];
        CHECK(s.level == diagnostic_msgs::msg::DiagnosticStatus::WARN);  // 4800 < 5000
        CHECK(text_is(s.name, "nano_lite: health"));
        CHECK(text_is(s.message, "low memory"));
        CHECK(text_is(s.hardware_id, "test-board"));
    }
    CHECK_STREQ(rig.value("uptime_s"), "42");
    CHECK_STREQ(rig.value("free_heap"), "9120");
    CHECK_STREQ(rig.value("relay"), "up");
    CHECK_STREQ(rig.value("armed"), "no");
    CHECK_STREQ(rig.value("led"), "off");
    CHECK(rig.heard.header.stamp.sec > 1735689600);  // the wall clock

    // From a periodic task, about once a period.
    rig.config.period_ns = 50'000'000;
    Rig timed;
    timed.config.period_ns = 50'000'000;
    timed.nn.emplace(timed.node, timed.reg, timed.log, timed.config);
    pal::PeriodicTask task;
    CHECK(timed.nn->start(&task).has_value());
    pal::sleep_ns(275'000'000);
    task.stop();
    CHECK(timed.heard_count >= 4 && timed.heard_count <= 7);
}

}  // namespace

AIROXR_TEST_MAIN(nano_node) {
    test_entity_check();
    test_led_needs_arming();
    test_diagnostics();
    return airoxr::test::finish("test_nano_node");
}
