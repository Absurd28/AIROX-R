// SPDX-License-Identifier: Apache-2.0
// PAL for Zephyr (Nano, and Space on Zephyr).
#include "airoxr/pal.hpp"

#include <zephyr/kernel.h>
#include <zephyr/random/random.h>

namespace airoxr::pal {

namespace {
// Wall clock = uptime + offset. Written rarely (time sync), read often.
std::int64_t g_wall_offset_ns = 0;
struct k_spinlock g_wall_lock;
}  // namespace

std::int64_t monotonic_ns() noexcept {
    return static_cast<std::int64_t>(k_ticks_to_ns_floor64(k_uptime_ticks()));
}

std::int64_t wall_ns() noexcept {
    k_spinlock_key_t key = k_spin_lock(&g_wall_lock);
    const std::int64_t offset = g_wall_offset_ns;
    k_spin_unlock(&g_wall_lock, key);
    return monotonic_ns() + offset;
}

bool set_wall_ns(std::int64_t now_ns) noexcept {
    const std::int64_t offset = now_ns - monotonic_ns();
    k_spinlock_key_t key = k_spin_lock(&g_wall_lock);
    g_wall_offset_ns = offset;
    k_spin_unlock(&g_wall_lock, key);
    return true;
}

void sleep_ns(std::int64_t ns) noexcept {
    if (ns > 0) {
        k_sleep(K_NSEC(ns));
    }
}

bool random_bytes(std::uint8_t* out, std::size_t len) noexcept {
#if defined(CONFIG_CSPRNG_ENABLED) || defined(CONFIG_TEST_CSPRNG_GENERATOR)
    return sys_csrand_get(out, len) == 0;
#else
    (void)out;
    (void)len;
    return false;
#endif
}

Mutex::Mutex() noexcept {
    k_mutex_init(&mutex_);
}

void Mutex::lock() noexcept {
    (void)k_mutex_lock(&mutex_, K_FOREVER);
}

void Mutex::unlock() noexcept {
    (void)k_mutex_unlock(&mutex_);
}

bool PeriodicTask::start(const char* name, std::int64_t period_ns, TaskFn fn, void* ctx,
                         int rt_priority) noexcept {
    if (running_ || period_ns <= 0 || fn == nullptr) {
        return false;
    }
    fn_ = fn;
    ctx_ = ctx;
    period_ns_ = period_ns;
    atomic_set(&stop_, 0);
    // Every Zephyr thread has a fixed priority (smaller is higher).
    // rt_priority > 0 gives the highest preemptible priority.
    const int prio = (rt_priority > 0) ? K_PRIO_PREEMPT(0) : CONFIG_AIROXR_PAL_TASK_PRIORITY;
    const k_tid_t tid = k_thread_create(&thread_, stack_, K_KERNEL_STACK_SIZEOF(stack_), entry,
                                        this, nullptr, nullptr, prio, 0, K_NO_WAIT);
    if (tid == nullptr) {
        return false;
    }
    if (name != nullptr) {
        (void)k_thread_name_set(tid, name);
    }
    running_ = true;
    return true;
}

void PeriodicTask::stop() noexcept {
    if (!running_) {
        return;
    }
    atomic_set(&stop_, 1);
    (void)k_thread_join(&thread_, K_FOREVER);
    running_ = false;
}

void PeriodicTask::entry(void* self, void* /*unused1*/, void* /*unused2*/) {
    static_cast<PeriodicTask*>(self)->loop();
}

void PeriodicTask::loop() noexcept {
    std::int64_t next = monotonic_ns();
    while (atomic_get(&stop_) == 0) {
        fn_(ctx_);
        next += period_ns_;
        const std::int64_t now = monotonic_ns();
        // Overran: skip missed periods. (No <algorithm> here: after Zephyr's
        // headers, its __unused macro breaks some C libraries' headers.)
        if (next < now) {
            next = now;
        }
        k_sleep(K_NSEC(next - now));
    }
}

}  // namespace airoxr::pal
