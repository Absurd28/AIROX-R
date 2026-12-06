// SPDX-License-Identifier: Apache-2.0
// Action classes and the permission broker's decision rule.
//
// Every action a robot can take is declared with one ActionClass. The broker
// decides from the class and the facts in ActionContext; the rule is code, not
// a prompt, and it is the same on every variant. See docs/design.md, section 5.1.
#pragma once

#include <cstdint>

namespace airoxr {

enum class ActionClass : std::uint8_t {
    kRead,       ///< Read a sensor or a parameter. Always allowed.
    kActuate,    ///< Bounded motion: allowed when armed and inside the safety envelope.
    kConfigure,  ///< Change a parameter, reboot a node: needs a signed confirmation token.
    kHazardous,  ///< Disable a limit, flash firmware: token, physical arm, and agreement.
};

enum class Decision : std::uint8_t {
    kAllow,              ///< Run it (and log it).
    kNeedsConfirmation,  ///< Ask a person; a signed token would allow it.
    kDeny,               ///< Refuse (and log why).
};

enum class Reason : std::uint8_t {
    kNone,             ///< Allowed.
    kNotArmed,         ///< Actuation requested while the robot is disarmed.
    kOutsideEnvelope,  ///< Request exceeds speed, torque or workspace limits.
    kNeedsToken,       ///< No valid signed confirmation token yet.
    kNoPhysicalArm,    ///< Hazardous action without the physical arm switch.
    kNoAgreement,      ///< Assistant's repeated samples did not agree.
    kInvalidRequest,   ///< Unknown action class (corrupted or out-of-range value).
    kBadToken,         ///< A token was supplied but failed verification (Broker only).
    kLogFailure,       ///< The decision could not be logged, so nothing runs (Broker only).
};

/// Facts the broker needs. Each field is established by code before the call
/// (token signature checked, envelope computed); the broker trusts none of them
/// to an LLM.
struct ActionContext {
    bool armed = false;            ///< Robot actuation is enabled.
    bool inside_envelope = false;  ///< Request is within the configured limits.
    bool valid_token = false;      ///< A signed token for this exact action was verified.
    bool physical_arm = false;     ///< The arm input (switch, or two-step arm command) is active.
    bool from_assistant = false;   ///< The request came from the AI assistant.
    bool agreement = false;        ///< Assistant samples agreed (2 of 3 by default).
};

struct Verdict {
    Decision decision;
    Reason reason;
};

/// The decision rule with an explicit physical-arm setting (used by tests).
Verdict evaluate(ActionClass cls, const ActionContext& ctx, bool require_physical_arm) noexcept;

/// The decision rule with the physical-arm setting from Kconfig
/// (CONFIG_AIROXR_REQUIRE_PHYSICAL_ARM).
Verdict evaluate(ActionClass cls, const ActionContext& ctx) noexcept;

const char* to_string(ActionClass cls) noexcept;
const char* to_string(Decision decision) noexcept;
const char* to_string(Reason reason) noexcept;

}  // namespace airoxr
