// SPDX-License-Identifier: Apache-2.0
// The Zenoh keys and attachments rmw_zenoh (ROS 2's Zenoh middleware) uses, so
// a stock ROS 2 node talks to an AIROX-R node with no bridge. Built to match
// rmw_zenoh_cpp on the lyrical branch (src/detail/liveliness_utils.cpp and
// attachment_helpers.cpp):
//
//   data key:   <domain>/<topic without outer slashes>/<pkg::msg::dds_::Name_>/<RIHS01_hash>
//   attachment: int64 sequence (LE), int64 source timestamp ns (LE),
//               a length byte (16), the 16-byte publisher GID. ROS 2 drops
//               samples without it.
//   liveliness: @ros2_lv/<domain>/<zid>/<nid>/<eid>/<kind>/<enclave>/<ns>/<node>
//               [/<topic>/<type>/<hash>/<qos>], with '/' in names written '%'.
//               Only graph tools (ros2 topic list, ...) need these.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/fixed.hpp"
#include "airoxr/span.hpp"

namespace airoxr::ros2 {

inline constexpr std::size_t kGidSize = 16;
using Gid = std::array<std::uint8_t, kGidSize>;

inline constexpr std::size_t kAttachmentSize = 8 + 8 + 1 + kGidSize;
using Attachment = std::array<std::uint8_t, kAttachmentSize>;

/// Longest key we build. Keys longer than this are refused.
inline constexpr std::size_t kMaxKeyLength = 383;
using Key = FixedString<kMaxKeyLength>;

/// History depth rclcpp uses by default (rmw_zenoh's own default is 42).
inline constexpr std::uint32_t kDefaultDepth = 10;

[[nodiscard]] Attachment make_attachment(std::int64_t sequence, std::int64_t timestamp_ns,
                                         const Gid& gid) noexcept;

/// What an rmw_zenoh attachment carries.
struct AttachmentInfo {
    std::int64_t sequence = 0;
    std::int64_t timestamp_ns = 0;
    Gid gid{};
};

/// Parse an rmw_zenoh attachment into out. False (out unchanged) if it is not one.
[[nodiscard]] bool parse_attachment(Span<const std::uint8_t> bytes, AttachmentInfo& out) noexcept;

/// The data key for topic (e.g. "/chatter") on domain.
[[nodiscard]] bool topic_key(Key& out, std::uint32_t domain, const char* topic,
                             const char* dds_type, const char* type_hash) noexcept;

/// Where a node is: names as ROS 2 gives them ("/" is the root namespace).
struct NodeId {
    std::uint32_t domain = 0;
    const char* zid = "";   ///< The Zenoh session id, as hex.
    std::uint32_t nid = 0;  ///< Node number within the session.
    const char* enclave = "/";
    const char* ns = "/";
    const char* name = "";
};

enum class EndpointKind : std::uint8_t { kPublisher, kSubscription };

/// Liveliness token announcing the node.
[[nodiscard]] bool node_token(Key& out, const NodeId& node) noexcept;

/// Liveliness token announcing a publisher or subscription with reliable,
/// volatile, keep-last(depth) QoS.
[[nodiscard]] bool endpoint_token(Key& out, const NodeId& node, std::uint32_t eid,
                                  EndpointKind kind, const char* topic, const char* dds_type,
                                  const char* type_hash,
                                  std::uint32_t depth = kDefaultDepth) noexcept;

}  // namespace airoxr::ros2
