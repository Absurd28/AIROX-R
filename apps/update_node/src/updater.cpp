// SPDX-License-Identifier: Apache-2.0
#include "updater.hpp"

#include <algorithm>
#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/cdr.hpp"

namespace airoxr::update {

namespace {

constexpr const char* kInstall = "update/install";
constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::size_t kReadBlock = 256;

void to_hex(const Sha256Digest& d, std::array<char, 2 * kSha256Size + 1>& out) noexcept {
    static constexpr std::array<char, 16> kDigits = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                     '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    for (std::size_t i = 0; i < d.size(); ++i) {
        out.at(2 * i) = kDigits.at(d.at(i) >> 4U);
        out.at(2 * i + 1) = kDigits.at(d.at(i) & 0x0FU);
    }
    out.at(2 * kSha256Size) = '\0';
}

}  // namespace

const char* to_string(State state) noexcept {
    switch (state) {
        case State::kIdle:
            return "idle";
        case State::kReceiving:
            return "receiving";
        case State::kRebooting:
            return "rebooting";
        case State::kRefused:
            return "refused";
        case State::kFailed:
            return "failed";
    }
    return "unknown";
}

Updater::Updater(Node& node, Slot& slot, ActionSink& log, const Config& config) noexcept
    : node_(node), slot_(slot), log_(log), config_(config) {}

bool Updater::start() noexcept {
    auto pub = node_.advertise<airoxr_msgs::msg::UpdateStatus>("/update/status");
    if (!pub) {
        return false;
    }
    pub_.emplace(pub.value());
    return node_.subscribe<airoxr_msgs::msg::UpdateBegin>("/update/begin", &Updater::on_begin, this)
               .has_value() &&
           node_.subscribe<airoxr_msgs::msg::UpdateChunk>("/update/chunk", &Updater::on_chunk, this)
               .has_value();
}

void Updater::on_begin(const airoxr_msgs::msg::UpdateBegin& msg, void* self) noexcept {
    auto* u = static_cast<Updater*>(self);
    const pal::LockGuard lock(u->mutex_);
    u->pending_chunk_.reset();
    u->pending_begin_ = msg;
}

void Updater::on_chunk(const airoxr_msgs::msg::UpdateChunk& msg, void* self) noexcept {
    auto* u = static_cast<Updater*>(self);
    const pal::LockGuard lock(u->mutex_);
    if (!u->pending_begin_) {  // a begin queued first is handled first
        u->pending_chunk_ = msg;
    }
}

void Updater::poll(bool force) noexcept {
    std::optional<airoxr_msgs::msg::UpdateBegin> begin;
    std::optional<airoxr_msgs::msg::UpdateChunk> chunk;
    {
        const pal::LockGuard lock(mutex_);
        begin.swap(pending_begin_);
        chunk.swap(pending_chunk_);
    }
    if (begin) {
        handle_begin(*begin);
    } else if (chunk) {
        handle_chunk(*chunk);
    }
    if (!changed_ && !force) {
        return;
    }
    changed_ = false;
    status_ = {};
    (void)msg_set(status_.state, to_string(state_));
    status_.received = received_;
    (void)msg_set(status_.detail, detail_);
    (void)msg_set(status_.version, config_.version);
    status_.confirmed = config_.confirmed;
    if (pub_) {
        (void)pub_->publish(status_);
    }
}

void Updater::handle_begin(const airoxr_msgs::msg::UpdateBegin& msg) noexcept {
    if (state_ == State::kRebooting) {
        return;  // already done: the caller is restarting
    }
    changed_ = true;
    received_ = 0;
    size_ = 0;
    detail_ = "";
    std::copy(msg.sha256.begin(), msg.sha256.end(), expected_.begin());
    to_hex(expected_, target_);

    ActionRequest req;
    req.action = kInstall;
    req.target = target_.data();
    req.action_class = ActionClass::kHazardous;
    req.origin = Origin::kOperator;
    req.physical_arm = (config_.arm_input != nullptr) && config_.arm_input(config_.arm_ctx);
    // The broker verifies the token from its CDR encoding; an empty one is none.
    std::array<std::uint8_t, 320> token{};
    if (!msg.confirmation.token.action.empty()) {
        const auto len = serialize(msg.confirmation, token.data(), token.size());
        if (len) {
            req.token = token.data();
            req.token_len = len.value();
        }
    }
    const Verdict verdict = node_.act(req);
    if (verdict.decision != Decision::kAllow) {
        state_ = State::kRefused;
        detail_ = to_string(verdict.reason);
        return;
    }
    if (msg.size == 0 || msg.size > slot_.capacity()) {
        fail("bad-size");
        return;
    }
    if (!slot_.open(msg.size)) {
        fail("slot-open");
        return;
    }
    size_ = msg.size;
    state_ = State::kReceiving;
}

void Updater::handle_chunk(const airoxr_msgs::msg::UpdateChunk& msg) noexcept {
    if (state_ != State::kReceiving) {
        return;  // nothing allowed in progress: ignore it
    }
    const std::size_t len = msg.data.size();
    if (msg.offset + len == received_ && msg.offset < received_) {
        changed_ = true;  // a resend of the last chunk: acknowledge it again
        return;
    }
    if (msg.offset != received_ || len == 0) {
        return;  // out of order: the sender resends from received
    }
    if (received_ + len > size_) {
        fail("overrun");
        return;
    }
    if (!slot_.write(&msg.data[0], len)) {  // len > 0: checked above
        fail("write");
        return;
    }
    received_ += static_cast<std::uint32_t>(len);
    changed_ = true;
    if (received_ == size_) {
        finish();
    }
}

void Updater::finish() noexcept {
    if (!slot_.close()) {
        fail("write");
        return;
    }
    // Read-back: hash what is in the slot now, not what was received.
    Sha256 hash;
    std::array<std::uint8_t, kReadBlock> block{};
    for (std::size_t off = 0; off < size_; off += kReadBlock) {
        const std::size_t n = std::min(kReadBlock, size_ - off);
        if (!slot_.read(off, block.data(), n)) {
            fail("read-back");
            return;
        }
        hash.update(block.data(), n);
    }
    if (hash.finish() != expected_) {
        fail("hash-mismatch");
        return;
    }
    if (!slot_.request_test_boot()) {
        fail("boot-request");
        return;
    }
    state_ = State::kRebooting;
    log_event("update/test-boot", "none");
}

void Updater::fail(const char* detail) noexcept {
    state_ = State::kFailed;
    detail_ = detail;
    changed_ = true;
    log_event("health/update", detail);
}

void Updater::log_event(const char* action, const char* reason) noexcept {
    ActionRecord record{};
    const std::int64_t wall = pal::wall_ns();
    record.stamp.sec = static_cast<std::int32_t>(wall / kNsPerSecond);
    record.stamp.nanosec = static_cast<std::uint32_t>(wall % kNsPerSecond);
    record.action_class = ActionRecord::CLASS_READ;
    record.origin = ActionRecord::ORIGIN_LOCAL;
    record.decision = (std::strcmp(reason, "none") == 0) ? ActionRecord::DECISION_ALLOW
                                                         : ActionRecord::DECISION_DENY;
    const char* node = node_.name();
    bool ok = msg_assign(record.node, node, std::min(std::strlen(node), kNodeNameMax));
    ok = msg_set(record.action, action) && ok;
    ok = msg_set(record.target, target_.data()) && ok;
    ok = msg_set(record.reason, reason) && ok;
    if (ok) {
        (void)log_.append(record);
    }
}

}  // namespace airoxr::update
