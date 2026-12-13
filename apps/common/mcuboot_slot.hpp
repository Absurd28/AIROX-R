// SPDX-License-Identifier: Apache-2.0
// The Updater's slot on Zephyr under MCUboot (apps/update_node, and
// base_controller with CONFIG_AIROXR_BASE_UPDATES): MCUboot's secondary slot,
// written through Zephyr's DFU image writer.
#pragma once

#include <zephyr/dfu/flash_img.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>

#include "updater.hpp"

namespace airoxr::apps {

/// MCUboot's secondary slot, written through Zephyr's DFU image writer.
class McubootSlot final : public update::Slot {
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

}  // namespace airoxr::apps
