// SPDX-License-Identifier: Apache-2.0
#include "arming.hpp"

#include <array>

#include "airoxr/cdr.hpp"

namespace airoxr::apps {

ArmOutcome request_arm(Node& node, const airoxr_msgs::msg::ArmRequest& msg, const char* target,
                       const char* arm_action, const char* disarm_action) noexcept {
    ActionRequest req;
    req.target = target;
    req.origin = Origin::kOperator;
    if (!msg.arm) {
        req.action = disarm_action;
        req.action_class = ActionClass::kRead;  // stopping is always allowed
        (void)node.act(req);
        return ArmOutcome::kDisarmed;
    }
    // The broker verifies the token from its CDR encoding.
    std::array<std::uint8_t, 320> token{};
    const auto len = serialize(msg.confirmation, token.data(), token.size());
    if (!len) {
        return ArmOutcome::kBadToken;
    }
    req.action = arm_action;
    req.action_class = ActionClass::kConfigure;
    req.token = token.data();
    req.token_len = len.value();
    const Verdict verdict = node.act(req);
    return (verdict.decision == Decision::kAllow) ? ArmOutcome::kArmed : ArmOutcome::kRefused;
}

}  // namespace airoxr::apps
