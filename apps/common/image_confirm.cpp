// SPDX-License-Identifier: Apache-2.0
#include "image_confirm.hpp"

#if defined(__ZEPHYR__)
#include <zephyr/kernel.h>
#if defined(CONFIG_BOOTLOADER_MCUBOOT)
#include <zephyr/dfu/mcuboot.h>
#endif
#else
#include <fcntl.h>
#include <unistd.h>

#include <cstdlib>
#endif

namespace airoxr::apps {

#if defined(__ZEPHYR__)

bool image_is_test() noexcept {
#if defined(CONFIG_BOOTLOADER_MCUBOOT)
    return !boot_is_img_confirmed();
#else
    return false;
#endif
}

bool image_confirm() noexcept {
#if defined(CONFIG_BOOTLOADER_MCUBOOT)
    return boot_write_img_confirmed() == 0;
#else
    return true;
#endif
}

#else

namespace {
const char* confirm_path() noexcept {
    const char* path = std::getenv("AIROXR_UPDATE_CONFIRM");
    return (path != nullptr && *path != '\0') ? path : nullptr;
}
}  // namespace

bool image_is_test() noexcept {
    return confirm_path() != nullptr;
}

bool image_confirm() noexcept {
    const char* path = confirm_path();
    if (path == nullptr) {
        return true;
    }
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    static constexpr char kText[] = "confirmed\n";
    const bool ok =
        ::write(fd, kText, sizeof(kText) - 1) == static_cast<ssize_t>(sizeof(kText) - 1) &&
        ::fsync(fd) == 0;
    return (::close(fd) == 0) && ok;
}

#endif

}  // namespace airoxr::apps
