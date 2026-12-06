// SPDX-License-Identifier: Apache-2.0
// Broker: every request is decided and logged; tokens are verified; nothing
// runs when the decision cannot be logged.
#include <array>
#include <cstring>

#include "airoxr/broker.hpp"
#include "check.hpp"
#include "crypto_helpers.hpp"

namespace {

using airoxr::ActionClass;
using airoxr::ActionLog;
using airoxr::ActionRecord;
using airoxr::ActionRequest;
using airoxr::Broker;
using airoxr::Decision;
using airoxr::Origin;
using airoxr::Reason;
using airoxr::Verdict;
using airoxr::test::kSecond;
using airoxr::test::sign;
using airoxr::test::SignedBytes;
using airoxr::test::TestSigner;

constexpr std::int64_t kNow = 1800000000LL * kSecond + 250;
std::int64_t g_now = kNow;
std::int64_t test_clock() noexcept {
    return g_now;
}

bool is(Verdict v, Decision d, Reason r) {
    return v.decision == d && v.reason == r;
}

template <typename S>
bool text_is(const S& s, const char* text) {
    return s.size() == std::strlen(text) && std::memcmp(s.data(), text, s.size()) == 0;
}

class FailingSink final : public airoxr::ActionSink {
  public:
    airoxr::Result<std::uint64_t, airoxr::LogError> append(const ActionRecord&) noexcept override {
        return airoxr::make_error(airoxr::LogError::kEncodeFailed);
    }
};

ActionLog<16> g_log;

ActionRequest request(const char* action, const char* target, ActionClass cls, Origin origin) {
    ActionRequest r;
    r.action = action;
    r.target = target;
    r.action_class = cls;
    r.origin = origin;
    return r;
}

void test_decisions_are_logged() {
    const TestSigner op(1, 7);
    const std::array<airoxr::TrustedKey, 1> keys = {op.trusted()};
    std::array<airoxr::NonceSlot, 4> slots{};
    airoxr::TokenVerifier verifier(keys, slots);
    Broker broker("test_node", &verifier, g_log, test_clock);

    // 0: a read is allowed.
    CHECK(is(broker.request(request("ReadImu", "imu/0", ActionClass::kRead, Origin::kLocal)),
             Decision::kAllow, Reason::kNone));

    // 1: hazardous without a token is not run: it needs a person's confirmation.
    ActionRequest flash =
        request("FlashFirmware", "node", ActionClass::kHazardous, Origin::kOperator);
    flash.physical_arm = true;
    CHECK(is(broker.request(flash), Decision::kNeedsConfirmation, Reason::kNeedsToken));

    // 2: the same with a valid signed token (and the arm input) is allowed.
    const SignedBytes token = sign(op, "FlashFirmware", "node", 1, kNow + 60 * kSecond);
    flash.token = token.data.data();
    flash.token_len = token.len;
    CHECK(is(broker.request(flash), Decision::kAllow, Reason::kNone));

    // 3: replaying that token is refused.
    CHECK(is(broker.request(flash), Decision::kDeny, Reason::kBadToken));

    // 4: a token for another target is refused, not turned into a prompt.
    const SignedBytes other = sign(op, "FlashFirmware", "other", 2, kNow + 60 * kSecond);
    flash.token = other.data.data();
    flash.token_len = other.len;
    CHECK(is(broker.request(flash), Decision::kDeny, Reason::kBadToken));

    // 5: a forged token (signed by an untrusted key with the trusted id).
    const TestSigner intruder(2, 7);
    const SignedBytes forged = sign(intruder, "FlashFirmware", "node", 3, kNow + 60 * kSecond);
    flash.token = forged.data.data();
    flash.token_len = forged.len;
    CHECK(is(broker.request(flash), Decision::kDeny, Reason::kBadToken));

    // 6: the assistant's hazardous proposal without agreement is refused.
    ActionRequest proposal =
        request("DisableLimit", "axis/0", ActionClass::kHazardous, Origin::kAssistant);
    CHECK(is(broker.request(proposal), Decision::kDeny, Reason::kNoAgreement));

    // 7: actuation while disarmed.
    CHECK(is(broker.request(request("Move", "arm", ActionClass::kActuate, Origin::kLocal)),
             Decision::kDeny, Reason::kNotArmed));

    // 8: configure with a valid token.
    ActionRequest configure =
        request("SetParam", "max_speed", ActionClass::kConfigure, Origin::kOperator);
    const SignedBytes cfg = sign(op, "SetParam", "max_speed", 4, kNow + 60 * kSecond);
    configure.token = cfg.data.data();
    configure.token_len = cfg.len;
    CHECK(is(broker.request(configure), Decision::kAllow, Reason::kNone));

    // 9: a name longer than the bound is refused and logged truncated.
    std::array<char, 80> long_name{};
    std::memset(long_name.data(), 'n', 70);
    CHECK(is(broker.request(request(long_name.data(), "x", ActionClass::kRead, Origin::kLocal)),
             Decision::kDeny, Reason::kInvalidRequest));

    // 10: an out-of-range class value.
    CHECK(is(broker.request(request("Odd", "x", static_cast<ActionClass>(9), Origin::kLocal)),
             Decision::kDeny, Reason::kInvalidRequest));

    // Every request is in the log, in order, with what was decided and why.
    CHECK(g_log.size() == 11);
    CHECK(g_log.verify().has_value());
    const ActionRecord& r0 = g_log.at(0);
    CHECK(text_is(r0.node, "test_node"));
    CHECK(text_is(r0.action, "ReadImu"));
    CHECK(text_is(r0.target, "imu/0"));
    CHECK(r0.decision == ActionRecord::DECISION_ALLOW);
    CHECK(r0.origin == ActionRecord::ORIGIN_LOCAL);
    CHECK(r0.stamp.sec == 1800000000);
    CHECK(r0.stamp.nanosec == 250U);
    CHECK(text_is(r0.reason, "none"));
    CHECK(text_is(g_log.at(1).reason, "needs-token"));
    CHECK(g_log.at(1).decision == ActionRecord::DECISION_NEEDS_CONFIRMATION);
    CHECK(g_log.at(1).action_class == ActionRecord::CLASS_HAZARDOUS);
    CHECK(g_log.at(2).decision == ActionRecord::DECISION_ALLOW);
    CHECK(text_is(g_log.at(3).reason, "bad-token:replayed"));
    CHECK(text_is(g_log.at(4).reason, "bad-token:wrong-target"));
    CHECK(text_is(g_log.at(5).reason, "bad-token:bad-signature"));
    CHECK(text_is(g_log.at(6).reason, "no-agreement"));
    CHECK(g_log.at(6).origin == ActionRecord::ORIGIN_ASSISTANT);
    CHECK(text_is(g_log.at(7).reason, "not-armed"));
    CHECK(g_log.at(8).decision == ActionRecord::DECISION_ALLOW);
    CHECK(g_log.at(9).action.size() == airoxr::kActionNameMax);
    CHECK(text_is(g_log.at(9).reason, "invalid-request"));
    CHECK(g_log.at(10).action_class == 9);
}

void test_hazardous_refusal_is_tamper_evident() {
    // The refusal of entry 1 (hazardous, no token) cannot be quietly rewritten.
    ActionLog<16>& log = g_log;
    CHECK(log.verify().has_value());
    ActionRecord& refusal = const_cast<ActionRecord&>(log.at(1));  // test only
    const ActionRecord original = refusal;
    refusal.decision = ActionRecord::DECISION_ALLOW;
    const auto v = log.verify();
    CHECK(!v.has_value() && v.error() == 1);
    refusal = original;
    CHECK(log.verify().has_value());
}

void test_no_tokens_without_verifier() {
    ActionLog<4> log;
    Broker broker("n", nullptr, log, test_clock);
    const TestSigner op(1, 7);
    const SignedBytes token = sign(op, "SetParam", "p", 1, kNow + kSecond);
    ActionRequest r = request("SetParam", "p", ActionClass::kConfigure, Origin::kOperator);
    r.token = token.data.data();
    r.token_len = token.len;
    CHECK(is(broker.request(r), Decision::kDeny, Reason::kBadToken));
    CHECK(text_is(log.at(0).reason, "bad-token:unknown-key"));
}

void test_unlogged_means_refused() {
    FailingSink sink;
    Broker broker("n", nullptr, sink, test_clock);
    CHECK(is(broker.request(request("ReadImu", "imu/0", ActionClass::kRead, Origin::kLocal)),
             Decision::kDeny, Reason::kLogFailure));
    CHECK_STREQ(airoxr::to_string(Reason::kLogFailure), "log-failure");
    CHECK_STREQ(airoxr::to_string(Reason::kBadToken), "bad-token");
}

}  // namespace

AIROXR_TEST_MAIN(broker) {
    test_decisions_are_logged();
    test_hazardous_refusal_is_tamper_evident();
    test_no_tokens_without_verifier();
    test_unlogged_means_refused();
    return airoxr::test::finish("test_broker");
}
