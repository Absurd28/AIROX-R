// SPDX-License-Identifier: Apache-2.0
#include "airoxr/action.hpp"
#include "airoxr/config.h"
#include "check.hpp"

using airoxr::ActionClass;
using airoxr::ActionContext;
using airoxr::Decision;
using airoxr::evaluate;
using airoxr::Reason;

namespace {

bool is(const airoxr::Verdict& v, Decision d, Reason r) {
    return v.decision == d && v.reason == r;
}

ActionContext everything_granted() {
    ActionContext c;
    c.armed = true;
    c.inside_envelope = true;
    c.valid_token = true;
    c.physical_arm = true;
    c.from_assistant = true;
    c.agreement = true;
    return c;
}

void reads_are_always_allowed() {
    const ActionContext nothing;
    CHECK(is(evaluate(ActionClass::kRead, nothing, true), Decision::kAllow, Reason::kNone));
    CHECK(is(evaluate(ActionClass::kRead, nothing, false), Decision::kAllow, Reason::kNone));
}

void actuation_needs_arm_and_envelope() {
    ActionContext c;
    CHECK(is(evaluate(ActionClass::kActuate, c, true), Decision::kDeny, Reason::kNotArmed));
    c.armed = true;
    CHECK(is(evaluate(ActionClass::kActuate, c, true), Decision::kDeny, Reason::kOutsideEnvelope));
    c.inside_envelope = true;
    CHECK(is(evaluate(ActionClass::kActuate, c, true), Decision::kAllow, Reason::kNone));
    // A token does not stand in for being armed.
    ActionContext t;
    t.valid_token = true;
    t.inside_envelope = true;
    CHECK(is(evaluate(ActionClass::kActuate, t, true), Decision::kDeny, Reason::kNotArmed));
}

void configuration_needs_a_token() {
    ActionContext c;
    CHECK(is(evaluate(ActionClass::kConfigure, c, true), Decision::kNeedsConfirmation,
             Reason::kNeedsToken));
    c.valid_token = true;
    CHECK(is(evaluate(ActionClass::kConfigure, c, true), Decision::kAllow, Reason::kNone));
}

void hazardous_needs_everything() {
    CHECK(is(evaluate(ActionClass::kHazardous, everything_granted(), true), Decision::kAllow,
             Reason::kNone));

    ActionContext c = everything_granted();
    c.valid_token = false;
    CHECK(is(evaluate(ActionClass::kHazardous, c, true), Decision::kNeedsConfirmation,
             Reason::kNeedsToken));

    c = everything_granted();
    c.physical_arm = false;
    CHECK(is(evaluate(ActionClass::kHazardous, c, true), Decision::kDeny, Reason::kNoPhysicalArm));
    // Only when the build does not require the physical arm.
    CHECK(is(evaluate(ActionClass::kHazardous, c, false), Decision::kAllow, Reason::kNone));

    // The assistant's proposal is refused, not put to a person, if its samples disagreed,
    // even with a token and the physical arm present.
    c = everything_granted();
    c.agreement = false;
    CHECK(is(evaluate(ActionClass::kHazardous, c, true), Decision::kDeny, Reason::kNoAgreement));

    // Agreement only matters for the assistant: a person's request does not need it.
    c.from_assistant = false;
    CHECK(is(evaluate(ActionClass::kHazardous, c, true), Decision::kAllow, Reason::kNone));
}

void unknown_class_is_refused() {
    const auto bogus = static_cast<ActionClass>(200);
    CHECK(
        is(evaluate(bogus, everything_granted(), false), Decision::kDeny, Reason::kInvalidRequest));
    CHECK_STREQ(airoxr::to_string(bogus), "unknown");
}

void kconfig_default_is_used() {
    ActionContext c = everything_granted();
    c.physical_arm = false;
    const auto v = evaluate(ActionClass::kHazardous, c);
#ifdef CONFIG_AIROXR_REQUIRE_PHYSICAL_ARM
    CHECK(is(v, Decision::kDeny, Reason::kNoPhysicalArm));
#else
    CHECK(is(v, Decision::kAllow, Reason::kNone));
#endif
}

void names() {
    CHECK_STREQ(airoxr::to_string(ActionClass::kHazardous), "hazardous");
    CHECK_STREQ(airoxr::to_string(Decision::kNeedsConfirmation), "needs-confirmation");
    CHECK_STREQ(airoxr::to_string(Reason::kNoAgreement), "no-agreement");
}

}  // namespace

AIROXR_TEST_MAIN(action) {
    reads_are_always_allowed();
    actuation_needs_arm_and_envelope();
    configuration_needs_a_token();
    hazardous_needs_everything();
    unknown_class_is_refused();
    kconfig_default_is_used();
    names();
    return airoxr::test::finish("test_action");
}
