// SPDX-License-Identifier: Apache-2.0
#include "airoxr/zenoh_transport.hpp"

#ifdef CONFIG_AIROXR_TRANSPORT_ZENOH

#include <zenoh-pico.h>

#include <new>

#if defined(__ZEPHYR__) && Z_FEATURE_MULTI_THREAD == 1
#include <stdlib.h>  // before Zephyr: see airoxr/pal.hpp
#include <zephyr/kernel.h>
#define AIROXR_ZENOH_LOW_PRIORITY_EXECUTOR 1
#endif

#if defined(__ZEPHYR__) && Z_FEATURE_LINK_SERIAL == 1
#include <stdlib.h>  // before Zephyr: see airoxr/pal.hpp
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <cstring>
#define AIROXR_ZENOH_DRAIN_SERIAL 1
#endif

#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
static_assert(Z_FEATURE_MULTI_THREAD == 0,
              "the cooperative PAL has no threads: build zenoh-pico with Z_FEATURE_MULTI_THREAD=0");
#endif

namespace airoxr {

#ifdef AIROXR_ZENOH_DRAIN_SERIAL
namespace {

/// Drop whatever waits in a serial locator's UART receive buffer, until the
/// line has been quiet for 50 ms. After a restart (an OTA test boot, say) the
/// router's keep-alives for the previous session are still queued there;
/// zenoh-pico's serial handshake reads them in place of the router's reply,
/// sees a bad frame and fails, every time.
void drain_serial(const char* locator) noexcept {
    constexpr const char* kPrefix = "serial/";
    if (std::strncmp(locator, kPrefix, std::strlen(kPrefix)) != 0) {
        return;
    }
    std::array<char, 48> name{};
    const char* dev = locator + std::strlen(kPrefix);
    std::size_t n = 0;
    while (dev[n] != '\0' && dev[n] != '#' && n + 1 < name.size()) {
        name.at(n) = dev[n];
        ++n;
    }
    const struct device* uart = device_get_binding(name.data());
    if (uart == nullptr) {
        return;
    }
    std::uint32_t dropped = 0;
    std::int64_t quiet_until = k_uptime_get() + 50;
    while (k_uptime_get() < quiet_until && dropped < 1'000'000U) {
        unsigned char c = 0;
        if (uart_poll_in(uart, &c) == 0) {
            ++dropped;
            quiet_until = k_uptime_get() + 50;
        } else {
            k_msleep(1);
        }
    }
    if (dropped > 0) {
        printk("zenoh: dropped %u stale bytes on %s\n", static_cast<unsigned>(dropped),
               name.data());
    }
}

}  // namespace
#endif

struct ZenohTransport::State {
    z_owned_session_t session{};
    std::array<z_owned_subscriber_t, kMaxSubscriptions> subs{};
    std::size_t sub_count = 0;
    std::array<z_owned_liveliness_token_t, kMaxTokens> tokens{};
    std::size_t token_count = 0;
};

// Receives samples for a subscription slot; a friend, so it can use the
// transport's receive buffers.
struct ZenohAccess {
    static void on_sample(z_loaned_sample_t* sample, void* arg) noexcept {
        const auto* slot = static_cast<const ZenohTransport::Slot*>(arg);
        ZenohTransport& self = *slot->self;

        const z_loaned_bytes_t* payload = z_sample_payload(sample);
        const std::size_t size = z_bytes_len(payload);
        if (size > self.rx_.size()) {
            ++self.dropped_;
            return;
        }
        z_bytes_reader_t reader = z_bytes_get_reader(payload);
        if (z_bytes_reader_read(&reader, self.rx_.data(), size) != size) {
            ++self.dropped_;
            return;
        }

        std::size_t attachment_size = 0;
        const z_loaned_bytes_t* attachment = z_sample_attachment(sample);
        if (attachment != nullptr) {
            attachment_size = z_bytes_len(attachment);
            if (attachment_size > self.rx_attachment_.size()) {
                attachment_size = 0;  // not one of ours; deliver without it
            } else {
                z_bytes_reader_t att_reader = z_bytes_get_reader(attachment);
                if (z_bytes_reader_read(&att_reader, self.rx_attachment_.data(), attachment_size) !=
                    attachment_size) {
                    attachment_size = 0;
                }
            }
        }
        slot->fn(Span<const std::uint8_t>(self.rx_.data(), size),
                 Span<const std::uint8_t>(self.rx_attachment_.data(), attachment_size), slot->ctx);
    }
};

ZenohTransport::ZenohTransport() noexcept {
    static_assert(sizeof(State) <= kStateSize, "raise ZenohTransport::kStateSize");
    static_assert(alignof(State) <= alignof(std::max_align_t), "State is over-aligned");
    new (storage_.data()) State{};
}

ZenohTransport::~ZenohTransport() {
    close();
    state().~State();
}

ZenohTransport::State& ZenohTransport::state() noexcept {
    // storage_ holds the State constructed in the constructor.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return *std::launder(reinterpret_cast<State*>(storage_.data()));
}

Status<TransportError> ZenohTransport::open(const char* locator) noexcept {
    if (open_) {
        return Ok{};
    }
    if (locator == nullptr || *locator == '\0') {
        return make_error(TransportError::kBadKey);
    }
    State& s = state();
#ifdef AIROXR_ZENOH_DRAIN_SERIAL
    drain_serial(locator);
#endif
    z_owned_config_t config;
    if (z_config_default(&config) < 0) {
        return make_error(TransportError::kBackend);
    }
    if (zp_config_insert(z_loan_mut(config), Z_CONFIG_MODE_KEY, Z_CONFIG_MODE_CLIENT) < 0 ||
        zp_config_insert(z_loan_mut(config), Z_CONFIG_CONNECT_KEY, locator) < 0) {
        z_drop(z_move(config));
        return make_error(TransportError::kBackend);
    }
#ifdef AIROXR_ZENOH_LOW_PRIORITY_EXECUTOR
    // zenoh-pico's executor thread inherits the priority of the thread that
    // calls z_open(). On Zephyr its serial link busy-polls the UART
    // (uart_zephyr.c, no sleep or yield), so at the caller's priority it
    // starves every thread below it: Core's periodic tasks and watchdog never
    // ran. Open at the lowest application priority, so every Core thread can
    // preempt it, then restore the caller's.
    const k_tid_t self_thread = k_current_get();
    const int caller_priority = k_thread_priority_get(self_thread);
    k_thread_priority_set(self_thread, K_LOWEST_APPLICATION_THREAD_PRIO);
    const z_result_t opened = z_open(&s.session, z_move(config), nullptr);
    k_thread_priority_set(self_thread, caller_priority);
#else
    const z_result_t opened = z_open(&s.session, z_move(config), nullptr);
#endif
    if (opened < 0) {
        return make_error(TransportError::kNotOpen);
    }

    const z_id_t zid = z_info_zid(z_loan(s.session));
    z_owned_string_t text;
    zid_.clear();
    if (z_id_to_string(&zid, &text) == Z_OK) {
        // A Zenoh id is at most 16 bytes, so 32 hex digits always fit.
        if (!zid_.append(z_string_data(z_loan(text)), z_string_len(z_loan(text)))) {
            zid_.clear();
        }
        z_drop(z_move(text));
    }
    open_ = true;
#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
    if (!poller_.start("zenoh", static_cast<std::int64_t>(CONFIG_AIROXR_ZENOH_POLL_MS) * 1000000,
                       &ZenohTransport::poll_task, this)) {
        close();
        return make_error(TransportError::kBackend);
    }
#endif
    return Ok{};
}

void ZenohTransport::poll() noexcept {
#if Z_FEATURE_MULTI_THREAD == 0
    // Executor steps per poll: enough for a read plus a due lease or
    // keep-alive task, few enough that one poll stays short.
    constexpr int kSpinsPerPoll = 4;
    if (!open_) {
        return;
    }
    const z_loaned_session_t* session = z_loan(state().session);
    for (int i = 0; i < kSpinsPerPoll; ++i) {
        if (!zp_spin_once(session)) {
            break;
        }
    }
#endif
}

#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
void ZenohTransport::poll_task(void* self) noexcept {
    static_cast<ZenohTransport*>(self)->poll();
}
#endif

void ZenohTransport::close() noexcept {
    if (!open_) {
        return;
    }
#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
    poller_.stop();
#endif
    State& s = state();
    for (std::size_t i = 0; i < s.token_count; ++i) {
        z_drop(z_move(s.tokens.at(i)));
    }
    s.token_count = 0;
    for (std::size_t i = 0; i < s.sub_count; ++i) {
        z_drop(z_move(s.subs.at(i)));
        slots_.at(i) = Slot{};
    }
    s.sub_count = 0;
    z_drop(z_move(s.session));
    open_ = false;
}

Status<TransportError> ZenohTransport::publish(const char* key, Span<const std::uint8_t> payload,
                                               Span<const std::uint8_t> attachment) noexcept {
    if (!open_) {
        return make_error(TransportError::kNotOpen);
    }
    if (payload.size() > rx_.size()) {
        return make_error(TransportError::kTooLarge);
    }
    z_view_keyexpr_t ke;
    if (key == nullptr || z_view_keyexpr_from_str(&ke, key) < 0) {
        return make_error(TransportError::kBadKey);
    }
    z_owned_bytes_t bytes;
    if (payload.empty()) {
        z_bytes_empty(&bytes);
    } else if (z_bytes_copy_from_buf(&bytes, payload.data(), payload.size()) < 0) {
        return make_error(TransportError::kBackend);
    }
    z_put_options_t options;
    z_put_options_default(&options);
    z_owned_bytes_t extra;
    if (!attachment.empty()) {
        if (z_bytes_copy_from_buf(&extra, attachment.data(), attachment.size()) < 0) {
            z_drop(z_move(bytes));
            return make_error(TransportError::kBackend);
        }
        options.attachment = z_move(extra);
    }
    if (z_put(z_loan(state().session), z_loan(ke), z_move(bytes), &options) < 0) {
        return make_error(TransportError::kBackend);
    }
    return Ok{};
}

Status<TransportError> ZenohTransport::subscribe(const char* key_expr, SampleFn fn,
                                                 void* ctx) noexcept {
    if (!open_) {
        return make_error(TransportError::kNotOpen);
    }
    State& s = state();
    if (s.sub_count == s.subs.size()) {
        return make_error(TransportError::kFull);
    }
    z_view_keyexpr_t ke;
    if (fn == nullptr || key_expr == nullptr || z_view_keyexpr_from_str(&ke, key_expr) < 0) {
        return make_error(TransportError::kBadKey);
    }
    Slot& slot = slots_.at(s.sub_count);
    slot = Slot{this, fn, ctx};
    z_owned_closure_sample_t callback;
    if (z_closure_sample(&callback, &ZenohAccess::on_sample, nullptr, &slot) < 0) {
        slot = Slot{};
        return make_error(TransportError::kBackend);
    }
    if (z_declare_subscriber(z_loan(s.session), &s.subs.at(s.sub_count), z_loan(ke),
                             z_move(callback), nullptr) < 0) {
        slot = Slot{};
        return make_error(TransportError::kBackend);
    }
    ++s.sub_count;
    return Ok{};
}

Status<TransportError> ZenohTransport::declare_token(const char* key) noexcept {
    if (!open_) {
        return make_error(TransportError::kNotOpen);
    }
    State& s = state();
    if (s.token_count == s.tokens.size()) {
        return make_error(TransportError::kFull);
    }
    z_view_keyexpr_t ke;
    if (key == nullptr || z_view_keyexpr_from_str(&ke, key) < 0) {
        return make_error(TransportError::kBadKey);
    }
    if (z_liveliness_declare_token(z_loan(s.session), &s.tokens.at(s.token_count), z_loan(ke),
                                   nullptr) < 0) {
        return make_error(TransportError::kBackend);
    }
    ++s.token_count;
    return Ok{};
}

}  // namespace airoxr

#endif  // CONFIG_AIROXR_TRANSPORT_ZENOH
