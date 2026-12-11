// SPDX-License-Identifier: Apache-2.0
// update_node (Zephyr, under MCUboot): installs a new firmware image received
// over the bus (updater.hpp), and confirms a freshly installed image only
// after a self-test.
//
// At start-up:
//  1. Set the wall clock (bus time or SNTP), so tokens can be checked.
//  2. Self-test: the router is reached (z_open), the node is announced, and
//     /update/status is published. CONFIG_AIROXR_UPDATE_SELFTEST_FAIL makes it
//     fail on purpose (the integration check's bad image).
//  3. If this image is not yet confirmed with MCUboot (it is being tested):
//     self-test passed -> confirm it; failed -> restart without confirming,
//     so MCUboot puts the previous image back.
//  4. Serve /update/begin and /update/chunk. After a verified image and a
//     test-boot request, restart into it.
//
// Every action-log entry is printed as "log: <decision> <action> <target>
// <reason>", and the state as "update_node: ...", for the checks to read.
//
// Limit: an unconfirmed image that hangs before step 3 is only reverted once
// something restarts the chip. A real board should enable a hardware watchdog
// that MCUboot's test boot does not feed; the emulated check does not have one.
#include <zephyr/devicetree.h>
#include <zephyr/dfu/flash_img.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/broker.hpp"
#include "airoxr/token.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "time_sync.hpp"
#include "updater.hpp"

namespace {

using airoxr::ActionRecord;

constexpr const char* kNode = "update_node";

class PrintingLog final : public airoxr::ActionSink {
  public:
    airoxr::Result<std::uint64_t, airoxr::LogError> append(
        const ActionRecord& record) noexcept override {
        static constexpr std::array<const char*, 3> kDecisions = {"allow", "confirm", "deny"};
        const char* d = record.decision < kDecisions.size() ? kDecisions.at(record.decision) : "?";
        std::printf("log: %s %.*s %.*s %.*s\n", d, static_cast<int>(record.action.size()),
                    record.action.data(), static_cast<int>(record.target.size()),
                    record.target.data(), static_cast<int>(record.reason.size()),
                    record.reason.data());
        return log_.append(record);
    }

  private:
    airoxr::ActionLog<CONFIG_AIROXR_ACTION_LOG_ENTRIES> log_;
};

/// MCUboot's secondary slot, written through Zephyr's DFU image writer.
class McubootSlot final : public airoxr::update::Slot {
  public:
    static constexpr std::uint8_t kArea = PARTITION_ID(slot1_partition);

    bool init() noexcept { return flash_area_open(kArea, &area_) == 0; }
    [[nodiscard]] std::size_t capacity() const noexcept override {
        return (area_ != nullptr) ? area_->fa_size : 0;
    }
    bool open(std::size_t /*size*/) noexcept override {
        // Erase the whole slot, trailer included, so the boot request that
        // follows writes to erased flash.
        return boot_erase_img_bank(kArea) == 0 && flash_img_init_id(&ctx_, kArea) == 0;
    }
    bool write(const std::uint8_t* data, std::size_t len) noexcept override {
        return flash_img_buffered_write(&ctx_, data, len, false) == 0;
    }
    bool close() noexcept override {
        return flash_img_buffered_write(&ctx_, nullptr, 0, true) == 0;
    }
    bool read(std::size_t offset, std::uint8_t* out, std::size_t len) noexcept override {
        return flash_area_read(area_, static_cast<off_t>(offset), out, len) == 0;
    }
    bool request_test_boot() noexcept override {
        return boot_request_upgrade(BOOT_UPGRADE_TEST) == 0;
    }

  private:
    const struct flash_area* area_ = nullptr;
    struct flash_img_context ctx_{};
};

#if DT_NODE_EXISTS(DT_ALIAS(airoxr_arm))
// The arm input: a button or key switch, active while held.
const struct gpio_dt_spec g_arm = GPIO_DT_SPEC_GET(DT_ALIAS(airoxr_arm), gpios);
bool arm_input(void* /*ctx*/) noexcept {
    return gpio_is_ready_dt(&g_arm) && gpio_pin_get_dt(&g_arm) == 1;
}
#endif

bool parse_key(const char* hex, airoxr::TrustedKey& key) {
    if (hex == nullptr || std::strlen(hex) != 2 * key.public_key.size()) {
        return false;
    }
    for (std::size_t i = 0; i < key.public_key.size(); ++i) {
        std::array<char, 3> byte = {hex[2 * i], hex[2 * i + 1], '\0'};
        char* end = nullptr;
        const unsigned long v = std::strtoul(byte.data(), &end, 16);
        if (end != byte.data() + 2) {
            return false;
        }
        key.public_key.at(i) = static_cast<std::uint8_t>(v);
    }
    key.id = 1;
    return true;
}

/// Reach the router, trying for about a minute. After a restart the router
/// may still hold the link's previous session: zenohd's serial link then
/// rejects the new INIT ("Unexpected Init flag"), drops the link and listens
/// again, so the next attempt gets through.
bool open_transport(airoxr::ZenohTransport& transport, const char* locator) {
    for (int attempt = 1; attempt <= 12; ++attempt) {
        if (transport.open(locator)) {
            if (attempt > 1) {
                std::printf("update_node: router reached on attempt %d\n", attempt);
            }
            return true;
        }
        k_sleep(K_SECONDS(5));
    }
    return false;
}

[[noreturn]] void restart(const char* why) {
    std::printf("update_node: restarting (%s)\n", why);
    // Let the console and the last /update/status go out. (ota_rollback.sh
    // power-cycles the emulated board in this window; see the script.)
    k_sleep(K_SECONDS(2));
    sys_reboot(SYS_REBOOT_COLD);
}

// Static: zenoh-pico's session and these tables are too big for a Zephyr stack.
airoxr::ZenohTransport g_transport;
PrintingLog g_log;
McubootSlot g_slot;
std::array<airoxr::TrustedKey, 1> g_keys{};
std::array<airoxr::NonceSlot, 8> g_nonces{};

}  // namespace

int main() {
    const bool confirmed = boot_is_img_confirmed();
    std::printf("update_node: version %s, %s\n", CONFIG_AIROXR_UPDATE_VERSION,
                confirmed ? "confirmed" : "not confirmed (test boot)");

    std::size_t key_count = 0;
    if (parse_key(CONFIG_AIROXR_UPDATE_OPERATOR_KEY, g_keys.at(0))) {
        key_count = 1;
    } else {
        std::printf("update_node: no operator key; nothing can be installed\n");
    }
    airoxr::TokenVerifier verifier(airoxr::Span<const airoxr::TrustedKey>(g_keys.data(), key_count),
                                   airoxr::Span<airoxr::NonceSlot>(g_nonces));
    airoxr::Broker broker(kNode, &verifier, g_log, &airoxr::pal::wall_ns);

    // Self-test, step by step. Any failure on an unconfirmed image reverts it.
    const char* failed = nullptr;
    if (!g_slot.init()) {
        failed = "no update slot";
    } else if (!open_transport(g_transport, CONFIG_AIROXR_ZENOH_LOCATOR)) {
        failed = "router not reached";
    }
#ifdef CONFIG_AIROXR_APP_BUS_TIME
    if (failed == nullptr) {
        (void)airoxr::apps::sync_wall_clock_from_bus(g_transport, 30);
    }
#elif defined(CONFIG_SNTP)
    if (failed == nullptr) {
        (void)airoxr::apps::sync_wall_clock();
    }
#endif
    airoxr::Node node(kNode, g_transport, &broker, nullptr);
    airoxr::update::Config config;
    config.version = CONFIG_AIROXR_UPDATE_VERSION;
    config.confirmed = confirmed;
#if DT_NODE_EXISTS(DT_ALIAS(airoxr_arm))
    if (gpio_is_ready_dt(&g_arm) && gpio_pin_configure_dt(&g_arm, GPIO_INPUT) == 0) {
        config.arm_input = &arm_input;
    }
#endif
    static airoxr::update::Updater updater(node, g_slot, g_log, config);
    if (failed == nullptr && !(node.announce() && updater.start())) {
        failed = "topics";
    }
#ifdef CONFIG_AIROXR_UPDATE_SELFTEST_FAIL
    if (failed == nullptr) {
        failed = "CONFIG_AIROXR_UPDATE_SELFTEST_FAIL";
    }
#endif
    if (failed == nullptr) {
        updater.poll(true);  // the first /update/status
    }

    if (failed != nullptr) {
        std::printf("update_node: self-test failed: %s\n", failed);
        if (!confirmed) {
            restart("not confirming this image; MCUboot reverts it");
        }
        return 1;  // a confirmed image stays; nothing more to do
    }
    if (!confirmed) {
        if (boot_write_img_confirmed() != 0) {
            restart("cannot confirm this image");
        }
        updater.set_confirmed(true);
        std::printf("update_node: self-test passed, image confirmed\n");
    }
    std::printf("update_node: ready, version %s\n", CONFIG_AIROXR_UPDATE_VERSION);

    std::int64_t next_status = airoxr::pal::monotonic_ns();
    for (;;) {
        const std::int64_t now = airoxr::pal::monotonic_ns();
        const bool force = now >= next_status;
        if (force) {
            next_status = now + 1'000'000'000;
        }
        updater.poll(force);
        if (updater.reboot_requested()) {
            restart("new image written and verified; MCUboot tests it next");
        }
        k_sleep(K_MSEC(5));
    }
}
