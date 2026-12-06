// SPDX-License-Identifier: Apache-2.0
// The permission broker: every action request on a node passes through it.
//
// Broker::request() checks a supplied confirmation token (TokenVerifier),
// applies the decision rule (evaluate() in action.hpp), and logs the decision
// to the action log, whether allowed or not. If the decision cannot be
// logged, the action is refused: nothing runs unlogged.
#pragma once

#include <cstddef>
#include <cstdint>

#include "airoxr/action.hpp"
#include "airoxr/action_log.hpp"
#include "airoxr/token.hpp"

namespace airoxr {

/// Who asked. Values match ActionRecord::ORIGIN_*.
enum class Origin : std::uint8_t {
    kLocal,      ///< Code on this node.
    kOperator,   ///< A person, through a console or a higher tier.
    kAssistant,  ///< The AI assistant (AIRA-R).
};

/// Longest action, target and node names (the bounds in ActionRecord.msg).
inline constexpr std::size_t kActionNameMax = 64;
inline constexpr std::size_t kNodeNameMax = 32;

/// One request. The facts (armed, inside_envelope, ...) are established by
/// code before the call; see ActionContext.
struct ActionRequest {
    const char* action = "";
    const char* target = "";
    ActionClass action_class = ActionClass::kRead;
    Origin origin = Origin::kLocal;
    /// A SignedConfirmation (CDR bytes), or nullptr for none.
    const std::uint8_t* token = nullptr;
    std::size_t token_len = 0;
    bool armed = false;
    bool inside_envelope = false;
    bool physical_arm = false;
    bool agreement = false;
};

/// Wall-clock time in ns since the Unix epoch.
using WallClockNs = std::int64_t (*)() noexcept;

class Broker {
  public:
    /// node must be at most kNodeNameMax characters. verifier may be nullptr
    /// (no tokens are then accepted). All references must outlive the broker.
    Broker(const char* node, TokenVerifier* verifier, ActionSink& log, WallClockNs clock) noexcept;

    /// Decide, log, and return the verdict. Run the action only on kAllow.
    Verdict request(const ActionRequest& req) noexcept;

  private:
    const char* node_;
    TokenVerifier* verifier_;
    ActionSink* log_;
    WallClockNs clock_;
};

}  // namespace airoxr
