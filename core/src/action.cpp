// SPDX-License-Identifier: Apache-2.0
#include "airoxr/action.hpp"

#include "airoxr/config.h"

namespace airoxr {

namespace {

constexpr Verdict allow() noexcept {
    return {Decision::kAllow, Reason::kNone};
}
constexpr Verdict deny(Reason r) noexcept {
    return {Decision::kDeny, r};
}
constexpr Verdict ask(Reason r) noexcept {
    return {Decision::kNeedsConfirmation, r};
}

}  // namespace

Verdict evaluate(ActionClass cls, const ActionContext& ctx, bool require_physical_arm) noexcept {
    switch (cls) {
        case ActionClass::kRead:
            return allow();

        case ActionClass::kActuate:
            if (!ctx.armed) {
                return deny(Reason::kNotArmed);
            }
            if (!ctx.inside_envelope) {
                return deny(Reason::kOutsideEnvelope);
            }
            return allow();

        case ActionClass::kConfigure:
            return ctx.valid_token ? allow() : ask(Reason::kNeedsToken);

        case ActionClass::kHazardous:
            // An assistant proposal that did not agree with itself is never put to a person.
            if (ctx.from_assistant && !ctx.agreement) {
                return deny(Reason::kNoAgreement);
            }
            if (!ctx.valid_token) {
                return ask(Reason::kNeedsToken);
            }
            if (require_physical_arm && !ctx.physical_arm) {
                return deny(Reason::kNoPhysicalArm);
            }
            return allow();
    }
    // Unknown class (corrupted value): refuse.
    return deny(Reason::kInvalidRequest);
}

Verdict evaluate(ActionClass cls, const ActionContext& ctx) noexcept {
#ifdef CONFIG_AIROXR_REQUIRE_PHYSICAL_ARM
    return evaluate(cls, ctx, true);
#else
    return evaluate(cls, ctx, false);
#endif
}

const char* to_string(ActionClass cls) noexcept {
    switch (cls) {
        case ActionClass::kRead:
            return "read";
        case ActionClass::kActuate:
            return "actuate";
        case ActionClass::kConfigure:
            return "configure";
        case ActionClass::kHazardous:
            return "hazardous";
    }
    return "unknown";
}

const char* to_string(Decision decision) noexcept {
    switch (decision) {
        case Decision::kAllow:
            return "allow";
        case Decision::kNeedsConfirmation:
            return "needs-confirmation";
        case Decision::kDeny:
            return "deny";
    }
    return "unknown";
}

const char* to_string(Reason reason) noexcept {
    switch (reason) {
        case Reason::kNone:
            return "none";
        case Reason::kNotArmed:
            return "not-armed";
        case Reason::kOutsideEnvelope:
            return "outside-envelope";
        case Reason::kNeedsToken:
            return "needs-token";
        case Reason::kNoPhysicalArm:
            return "no-physical-arm";
        case Reason::kNoAgreement:
            return "no-agreement";
        case Reason::kInvalidRequest:
            return "invalid-request";
        case Reason::kBadToken:
            return "bad-token";
        case Reason::kLogFailure:
            return "log-failure";
    }
    return "unknown";
}

}  // namespace airoxr
