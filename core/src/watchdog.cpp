// SPDX-License-Identifier: Apache-2.0
#include "airoxr/watchdog.hpp"

#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/msg_containers.hpp"

namespace airoxr {

namespace {
constexpr std::int64_t kNsPerSecond = 1000000000LL;
}  // namespace

const char* to_string(WatchdogError error) noexcept {
    switch (error) {
        case WatchdogError::kFull:
            return "full";
        case WatchdogError::kBadDeadline:
            return "bad-deadline";
        case WatchdogError::kBadName:
            return "bad-name";
    }
    return "unknown";
}

TaskWatchdog::TaskWatchdog(const char* node, ActionSink* log, TripFn on_trip, void* ctx) noexcept
    : node_((node == nullptr) ? "" : node), log_(log), on_trip_(on_trip), ctx_(ctx) {}

Result<std::size_t, WatchdogError> TaskWatchdog::add(const char* name,
                                                     std::int64_t deadline_ns) noexcept {
    if (name == nullptr || std::strlen(name) == 0 || std::strlen(name) > kActionNameMax) {
        return make_error(WatchdogError::kBadName);
    }
    if (deadline_ns <= 0) {
        return make_error(WatchdogError::kBadDeadline);
    }
    const pal::LockGuard lock(mutex_);
    for (std::size_t i = 0; i < channels_.size(); ++i) {
        Channel& c = channels_.at(i);
        if (!c.used) {
            c = Channel{name, deadline_ns, pal::monotonic_ns(), 0, false, true};
            return i;
        }
    }
    return make_error(WatchdogError::kFull);
}

void TaskWatchdog::feed(std::size_t channel) noexcept {
    if (channel >= channels_.size()) {
        return;
    }
    const std::int64_t now = pal::monotonic_ns();
    const pal::LockGuard lock(mutex_);
    Channel& c = channels_.at(channel);
    c.last_feed_ns = now;
    c.tripped = false;
}

bool TaskWatchdog::start(std::int64_t check_period_ns) noexcept {
    return monitor_.start("airoxr_wdog", check_period_ns, &TaskWatchdog::monitor, this);
}

void TaskWatchdog::stop() noexcept {
    monitor_.stop();
}

void TaskWatchdog::monitor(void* self) noexcept {
    auto* wd = static_cast<TaskWatchdog*>(self);
    wd->check(pal::monotonic_ns());
}

void TaskWatchdog::check(std::int64_t now_ns) noexcept {
    // Collect trips under the lock; report them after releasing it, so the
    // callback and the log never run with the watchdog locked.
    std::array<const char*, kMaxTasks> tripped{};
    std::size_t count = 0;
    {
        const pal::LockGuard lock(mutex_);
        for (Channel& c : channels_) {
            if (c.used && !c.tripped && now_ns - c.last_feed_ns > c.deadline_ns) {
                c.tripped = true;
                ++c.trips;
                tripped.at(count) = c.name;
                ++count;
            }
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        log_trip(tripped.at(i));
        if (on_trip_ != nullptr) {
            on_trip_(tripped.at(i), ctx_);
        }
    }
}

std::uint32_t TaskWatchdog::trips(std::size_t channel) const noexcept {
    if (channel >= channels_.size()) {
        return 0;
    }
    const pal::LockGuard lock(mutex_);
    return channels_.at(channel).trips;
}

void TaskWatchdog::log_trip(const char* name) noexcept {
    if (log_ == nullptr) {
        return;
    }
    const std::int64_t wall = pal::wall_ns();
    ActionRecord record{};
    record.stamp.sec = static_cast<std::int32_t>(wall / kNsPerSecond);
    record.stamp.nanosec = static_cast<std::uint32_t>(wall % kNsPerSecond);
    record.action_class = ActionRecord::CLASS_READ;
    record.origin = ActionRecord::ORIGIN_LOCAL;
    record.decision = ActionRecord::DECISION_DENY;
    const std::size_t node_len = std::strlen(node_);
    bool ok = msg_assign(record.node, node_, (node_len < kNodeNameMax) ? node_len : kNodeNameMax);
    ok = msg_set(record.action, "health/watchdog") && ok;
    ok = msg_set(record.target, name) && ok;
    ok = msg_set(record.reason, "missed-deadline") && ok;
    if (ok) {
        (void)log_->append(record);  // a full or failing log cannot stop the report
    }
}

}  // namespace airoxr
