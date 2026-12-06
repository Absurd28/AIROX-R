// SPDX-License-Identifier: Apache-2.0
#include "airoxr/broker.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <iterator>

#include "airoxr/msg_containers.hpp"

namespace airoxr {

namespace {

using airoxr_msgs::msg::ActionRecord;

static_assert(static_cast<std::uint8_t>(Origin::kLocal) == ActionRecord::ORIGIN_LOCAL);
static_assert(static_cast<std::uint8_t>(Origin::kOperator) == ActionRecord::ORIGIN_OPERATOR);
static_assert(static_cast<std::uint8_t>(Origin::kAssistant) == ActionRecord::ORIGIN_ASSISTANT);
static_assert(static_cast<std::uint8_t>(ActionClass::kRead) == ActionRecord::CLASS_READ);
static_assert(static_cast<std::uint8_t>(ActionClass::kActuate) == ActionRecord::CLASS_ACTUATE);
static_assert(static_cast<std::uint8_t>(ActionClass::kConfigure) == ActionRecord::CLASS_CONFIGURE);
static_assert(static_cast<std::uint8_t>(ActionClass::kHazardous) == ActionRecord::CLASS_HAZARDOUS);
static_assert(static_cast<std::uint8_t>(Decision::kAllow) == ActionRecord::DECISION_ALLOW);
static_assert(static_cast<std::uint8_t>(Decision::kNeedsConfirmation) ==
              ActionRecord::DECISION_NEEDS_CONFIRMATION);
static_assert(static_cast<std::uint8_t>(Decision::kDeny) == ActionRecord::DECISION_DENY);

constexpr std::int64_t kNsPerSecond = 1000000000LL;
constexpr std::size_t kReasonMax = 48;

const char* or_empty(const char* s) noexcept {
    return (s == nullptr) ? "" : s;
}

/// Copy at most max characters of text (the log keeps a truncated name).
template <typename S>
bool assign_truncated(S& out, const char* text, std::size_t max) noexcept {
    const std::size_t n = std::strlen(text);
    return msg_assign(out, text, (n < max) ? n : max);
}

/// "bad-token:<token error>", or just the reason.
template <typename S>
bool assign_reason(S& out, Reason reason, const TokenError* token_error) noexcept {
    std::array<char, kReasonMax + 1> text{};
    std::size_t len = 0;
    const auto put = [&](const char* part) {
        const std::size_t n = std::strlen(part);
        const std::size_t take = (n < kReasonMax - len) ? n : kReasonMax - len;
        std::copy_n(part, take, std::next(text.begin(), static_cast<std::ptrdiff_t>(len)));
        len += take;
    };
    put(to_string(reason));
    if (token_error != nullptr) {
        put(":");
        put(to_string(*token_error));
    }
    return msg_assign(out, text.data(), len);
}

}  // namespace

Broker::Broker(const char* node, TokenVerifier* verifier, ActionSink& log,
               WallClockNs clock) noexcept
    : node_(or_empty(node)), verifier_(verifier), log_(&log), clock_(clock) {}

Verdict Broker::request(const ActionRequest& req) noexcept {
    const char* action = or_empty(req.action);
    const char* target = or_empty(req.target);
    const std::int64_t now = (clock_ != nullptr) ? clock_() : 0;

    Verdict verdict{Decision::kDeny, Reason::kInvalidRequest};
    TokenError token_error = TokenError::kMalformed;
    bool bad_token = false;

    const bool names_ok =
        std::strlen(action) <= kActionNameMax && std::strlen(target) <= kActionNameMax;
    if (names_ok) {
        ActionContext ctx;
        ctx.armed = req.armed;
        ctx.inside_envelope = req.inside_envelope;
        ctx.physical_arm = req.physical_arm;
        ctx.from_assistant = req.origin == Origin::kAssistant;
        ctx.agreement = req.agreement;
        if (req.token != nullptr) {
            if (verifier_ == nullptr) {
                bad_token = true;
                token_error = TokenError::kUnknownKey;
            } else {
                const auto checked =
                    verifier_->verify(req.token, req.token_len, action, target, now);
                ctx.valid_token = checked.has_value();
                if (!checked) {
                    bad_token = true;
                    token_error = checked.error();
                }
            }
        }
        // A token that fails verification is refused outright: it is either
        // a mistake or a forgery, and neither should turn into a prompt.
        verdict = bad_token ? Verdict{Decision::kDeny, Reason::kBadToken}
                            : evaluate(req.action_class, ctx);
    }

    ActionRecord record{};
    record.stamp.sec = static_cast<std::int32_t>(now / kNsPerSecond);
    record.stamp.nanosec = static_cast<std::uint32_t>(now % kNsPerSecond);
    record.action_class = static_cast<std::uint8_t>(req.action_class);
    record.origin = static_cast<std::uint8_t>(req.origin);
    record.decision = static_cast<std::uint8_t>(verdict.decision);
    bool filled = assign_truncated(record.node, node_, kNodeNameMax);
    filled = assign_truncated(record.action, action, kActionNameMax) && filled;
    filled = assign_truncated(record.target, target, kActionNameMax) && filled;
    filled =
        assign_reason(record.reason, verdict.reason, bad_token ? &token_error : nullptr) && filled;
    if (!filled || !log_->append(record)) {
        return {Decision::kDeny, Reason::kLogFailure};
    }
    return verdict;
}

}  // namespace airoxr
