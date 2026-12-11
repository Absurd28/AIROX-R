// SPDX-License-Identifier: Apache-2.0
// Arming through the permission broker, shared by the apps that drive
// something (base_controller, nano_node).
//
// Arming is a configure action: the broker allows it only with a valid signed
// confirmation token for exactly this action and target (and logs either
// way). Disarming is always allowed, and logged as a read.
#pragma once

#include "airoxr/node.hpp"
#include "airoxr_msgs/msg/arm_request.hpp"

namespace airoxr::apps {

enum class ArmOutcome : std::uint8_t {
    kArmed,     ///< the broker allowed arming
    kDisarmed,  ///< a disarm request (always allowed)
    kRefused,   ///< the broker refused (no, bad, expired or replayed token)
    kBadToken,  ///< the confirmation could not be encoded for the broker
};

/// Put msg to the broker as arm_action/disarm_action on target, from an
/// operator. The caller changes its own armed state from the outcome.
ArmOutcome request_arm(Node& node, const airoxr_msgs::msg::ArmRequest& msg, const char* target,
                       const char* arm_action, const char* disarm_action) noexcept;

}  // namespace airoxr::apps
