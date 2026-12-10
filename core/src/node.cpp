// SPDX-License-Identifier: Apache-2.0
#include "airoxr/node.hpp"

namespace airoxr {

namespace {
// The node id within its session. One node per process for now.
constexpr std::uint32_t kNodeNumber = 0;
}  // namespace

const char* to_string(NodeError error) noexcept {
    switch (error) {
        case NodeError::kTransport:
            return "transport";
        case NodeError::kBadTopic:
            return "bad-topic";
        case NodeError::kFull:
            return "full";
        case NodeError::kNoRandom:
            return "no-random";
        case NodeError::kEncode:
            return "encode";
    }
    return "unknown";
}

Node::Node(const char* name, Transport& transport, Broker* broker, TaskWatchdog* watchdog,
           std::uint32_t domain) noexcept
    : name_((name == nullptr) ? "" : name),
      transport_(&transport),
      broker_(broker),
      watchdog_(watchdog),
      domain_(domain) {}

ros2::NodeId Node::id() const noexcept {
    ros2::NodeId node;
    node.domain = domain_;
    node.zid = transport_->session_id();
    node.nid = kNodeNumber;
    node.name = name_;
    return node;
}

Status<NodeError> Node::announce() noexcept {
    ros2::Key key;
    if (!ros2::node_token(key, id())) {
        return make_error(NodeError::kBadTopic);
    }
    if (!transport_->declare_token(key.c_str())) {
        return make_error(NodeError::kTransport);
    }
    return Ok{};
}

Status<NodeError> Node::announce_endpoint(ros2::EndpointKind kind, const char* topic,
                                          const char* dds_type, const char* type_hash) noexcept {
    ros2::Key key;
    if (!ros2::endpoint_token(key, id(), next_entity_, kind, topic, dds_type, type_hash)) {
        return make_error(NodeError::kBadTopic);
    }
    ++next_entity_;
    if (!transport_->declare_token(key.c_str())) {
        return make_error(NodeError::kTransport);
    }
    return Ok{};
}

Status<NodeError> Node::add_subscription(const char* topic, const char* dds_type,
                                         const char* type_hash,
                                         bool (*dispatch_fn)(Span<const std::uint8_t>, ErasedFn,
                                                             void*) noexcept,
                                         ErasedFn fn, void* ctx) noexcept {
    if (sub_count_ == subs_.size()) {
        return make_error(NodeError::kFull);
    }
    ros2::Key key;
    if (!ros2::topic_key(key, domain_, topic, dds_type, type_hash)) {
        return make_error(NodeError::kBadTopic);
    }
    Subscription& sub = subs_.at(sub_count_);
    sub = Subscription{dispatch_fn, fn, ctx, this};
    if (!transport_->subscribe(key.c_str(), &Node::on_sample, &sub)) {
        sub = Subscription{};
        return make_error(NodeError::kTransport);
    }
    ++sub_count_;
    const auto announced =
        announce_endpoint(ros2::EndpointKind::kSubscription, topic, dds_type, type_hash);
    if (!announced) {
        return make_error(announced.error());
    }
    return Ok{};
}

void Node::on_sample(Span<const std::uint8_t> payload, Span<const std::uint8_t> /*attachment*/,
                     void* ctx) noexcept {
    const auto* sub = static_cast<const Subscription*>(ctx);
    if (!sub->dispatch(payload, sub->fn, sub->ctx)) {
        ++sub->node->dropped_;
    }
}

Verdict Node::act(const ActionRequest& request) noexcept {
    if (broker_ == nullptr) {
        return (request.action_class == ActionClass::kRead)
                   ? Verdict{Decision::kAllow, Reason::kNone}
                   : Verdict{Decision::kDeny, Reason::kInvalidRequest};
    }
    return broker_->request(request);
}

Status<NodeError> Node::every(pal::PeriodicTask& task, const char* name, std::int64_t period_ns,
                              pal::TaskFn fn, void* ctx) noexcept {
    if (periodic_count_ == periodic_.size()) {
        return make_error(NodeError::kFull);
    }
    if (fn == nullptr || period_ns <= 0) {
        return make_error(NodeError::kBadTopic);
    }
    Periodic& p = periodic_.at(periodic_count_);
    p = Periodic{fn, ctx, watchdog_, 0};
    if (watchdog_ != nullptr) {
        const auto channel = watchdog_->add(name, 3 * period_ns);
        if (!channel) {
            p = Periodic{};
            return make_error(NodeError::kFull);
        }
        p.channel = channel.value();
    }
    if (!task.start(name, period_ns, &Node::run_periodic, &p)) {
        p = Periodic{};
        return make_error(NodeError::kFull);
    }
    ++periodic_count_;
    return Ok{};
}

void Node::run_periodic(void* ctx) noexcept {
    const auto* p = static_cast<const Periodic*>(ctx);
    p->fn(p->ctx);
    if (p->watchdog != nullptr) {
        p->watchdog->feed(p->channel);
    }
}

}  // namespace airoxr
