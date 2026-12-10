// SPDX-License-Identifier: Apache-2.0
// Node: what robot code is written against. A node has a name, publishes and
// subscribes to typed messages over a Transport (wire-compatible with ROS 2's
// rmw_zenoh), asks its Broker before acting, and runs periodic work that the
// TaskWatchdog watches. No heap: every table is fixed-size.
//
//   Node node("wheel_controller", transport, &broker, &watchdog);
//   node.announce();
//   auto pub = node.advertise<std_msgs::msg::String>("/chatter");
//   pub.value().publish(msg);
//   node.subscribe<std_msgs::msg::String>("/chatter", on_chatter, ctx);
//
// Subscription callbacks run on the transport's receive thread.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/broker.hpp"
#include "airoxr/cdr.hpp"
#include "airoxr/config.h"
#include "airoxr/pal.hpp"
#include "airoxr/ros2_keys.hpp"
#include "airoxr/transport.hpp"
#include "airoxr/watchdog.hpp"

namespace airoxr {

/// Largest encoded message (CONFIG_AIROXR_TRANSPORT_MTU).
inline constexpr std::size_t kTransportMtu = CONFIG_AIROXR_TRANSPORT_MTU;

enum class NodeError : std::uint8_t {
    kTransport,  ///< The transport refused (see the log or the transport).
    kBadTopic,   ///< Empty topic, or the key would be too long.
    kFull,       ///< No free subscription or periodic-task slot.
    kNoRandom,   ///< No secure random source for the publisher id.
    kEncode,     ///< The message does not encode (too large, string too long).
};

const char* to_string(NodeError error) noexcept;

/// Sends one message type on one topic. Made by Node::advertise().
template <typename T>
class Publisher {
  public:
    /// Encode msg and send it, with the attachment ROS 2 expects.
    Status<NodeError> publish(const T& msg) noexcept {
        std::array<std::uint8_t, kTransportMtu> buffer{};
        const auto encoded = serialize(msg, buffer.data(), buffer.size());
        if (!encoded) {
            return make_error(NodeError::kEncode);
        }
        ++sequence_;
        const ros2::Attachment attachment = ros2::make_attachment(sequence_, pal::wall_ns(), gid_);
        const auto sent = transport_->publish(
            key_.c_str(), Span<const std::uint8_t>(buffer.data(), encoded.value()), attachment);
        if (!sent) {
            return make_error(NodeError::kTransport);
        }
        return Ok{};
    }

    [[nodiscard]] const char* key() const noexcept { return key_.c_str(); }
    [[nodiscard]] std::int64_t sequence() const noexcept { return sequence_; }
    [[nodiscard]] const ros2::Gid& gid() const noexcept { return gid_; }

  private:
    friend class Node;
    Publisher(Transport* transport, const ros2::Key& key, const ros2::Gid& gid) noexcept
        : transport_(transport), key_(key), gid_(gid) {}

    Transport* transport_;
    ros2::Key key_;
    ros2::Gid gid_;
    std::int64_t sequence_ = 0;
};

class Node {
  public:
    static constexpr std::size_t kMaxSubscriptions = 8;
    static constexpr std::size_t kMaxPeriodic = 4;

    /// name must outlive the node. broker and watchdog may be nullptr.
    Node(const char* name, Transport& transport, Broker* broker, TaskWatchdog* watchdog,
         std::uint32_t domain = CONFIG_AIROXR_ROS_DOMAIN_ID) noexcept;

    /// Announce the node to ROS 2 graph tools (a liveliness token).
    Status<NodeError> announce() noexcept;

    /// A publisher of T on topic ("/chatter"); also announced to graph tools.
    template <typename T>
    Result<Publisher<T>, NodeError> advertise(const char* topic) noexcept {
        ros2::Key key;
        if (!ros2::topic_key(key, domain_, topic, T::kDdsTypeName, T::kTypeHash)) {
            return make_error(NodeError::kBadTopic);
        }
        ros2::Gid gid{};
        if (!pal::random_bytes(gid.data(), gid.size())) {
            return make_error(NodeError::kNoRandom);
        }
        const auto announced =
            announce_endpoint(ros2::EndpointKind::kPublisher, topic, T::kDdsTypeName, T::kTypeHash);
        if (!announced) {
            return make_error(announced.error());
        }
        return Publisher<T>(transport_, key, gid);
    }

    /// Call fn(msg, ctx) for each T received on topic. Samples that do not
    /// decode as T are dropped (and counted in dropped()).
    template <typename T>
    Status<NodeError> subscribe(const char* topic, void (*fn)(const T& msg, void* ctx) noexcept,
                                void* ctx) noexcept {
        if (fn == nullptr) {
            return make_error(NodeError::kBadTopic);
        }
        // The function pointer is stored type-erased and restored, with the
        // same type, only in dispatch<T>.
        // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
        return add_subscription(topic, T::kDdsTypeName, T::kTypeHash, &Node::dispatch<T>,
                                reinterpret_cast<ErasedFn>(fn), ctx);
        // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    }

    /// Ask the broker (which logs the decision). Without a broker, everything
    /// but reads is refused.
    Verdict act(const ActionRequest& request) noexcept;

    /// Run fn(ctx) every period_ns on task, watched by the watchdog with a
    /// deadline of 3 periods. task must outlive the node.
    Status<NodeError> every(pal::PeriodicTask& task, const char* name, std::int64_t period_ns,
                            pal::TaskFn fn, void* ctx) noexcept;

    [[nodiscard]] const char* name() const noexcept { return name_; }
    [[nodiscard]] std::uint32_t dropped() const noexcept { return dropped_; }

  private:
    using ErasedFn = void (*)();
    struct Subscription {
        bool (*dispatch)(Span<const std::uint8_t> payload, ErasedFn fn,
                         void* ctx) noexcept = nullptr;
        ErasedFn fn = nullptr;
        void* ctx = nullptr;
        Node* node = nullptr;
    };
    struct Periodic {
        pal::TaskFn fn = nullptr;
        void* ctx = nullptr;
        TaskWatchdog* watchdog = nullptr;
        std::size_t channel = 0;
    };

    template <typename T>
    static bool dispatch(Span<const std::uint8_t> payload, ErasedFn fn, void* ctx) noexcept {
        T msg{};
        if (!deserialize(payload.data(), payload.size(), msg)) {
            return false;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        reinterpret_cast<void (*)(const T&, void*) noexcept>(fn)(msg, ctx);
        return true;
    }
    static void on_sample(Span<const std::uint8_t> payload, Span<const std::uint8_t> attachment,
                          void* ctx) noexcept;
    static void run_periodic(void* ctx) noexcept;

    Status<NodeError> announce_endpoint(ros2::EndpointKind kind, const char* topic,
                                        const char* dds_type, const char* type_hash) noexcept;
    Status<NodeError> add_subscription(const char* topic, const char* dds_type,
                                       const char* type_hash,
                                       bool (*dispatch)(Span<const std::uint8_t>, ErasedFn,
                                                        void*) noexcept,
                                       ErasedFn fn, void* ctx) noexcept;
    [[nodiscard]] ros2::NodeId id() const noexcept;

    const char* name_;
    Transport* transport_;
    Broker* broker_;
    TaskWatchdog* watchdog_;
    std::uint32_t domain_;
    std::uint32_t next_entity_ = 1;
    std::uint32_t dropped_ = 0;
    std::array<Subscription, kMaxSubscriptions> subs_{};
    std::size_t sub_count_ = 0;
    std::array<Periodic, kMaxPeriodic> periodic_{};
    std::size_t periodic_count_ = 0;
};

}  // namespace airoxr
