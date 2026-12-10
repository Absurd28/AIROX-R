// SPDX-License-Identifier: Apache-2.0
// Linux device backends: thin wrappers over the kernel's character devices
// and sysfs. See airoxr/hal_linux.hpp.
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/hal_linux.hpp"

// This file is the boundary with the Linux kernel: ioctl(), open() and
// snprintf() are C varargs functions, and the kernel's uAPI structs contain
// unions. Those two rules are off here and nowhere else.
// NOLINTBEGIN(cppcoreguidelines-pro-type-vararg,cppcoreguidelines-pro-type-union-access)
namespace airoxr::hal {

namespace {

bool copy_path(LinuxPath& dst, const char* src) noexcept {
    dst.at(0) = '\0';
    if (src == nullptr) {
        return false;
    }
    const std::size_t n = std::strlen(src);
    if (n == 0 || n >= dst.size()) {
        return false;
    }
    std::memcpy(dst.data(), src, n + 1);
    return true;
}

bool join(LinuxPath& dst, const LinuxPath& dir, const char* name) noexcept {
    const int n = std::snprintf(dst.data(), dst.size(), "%s/%s", dir.data(), name);
    return n > 0 && static_cast<std::size_t>(n) < dst.size();
}

bool is_dir(const LinuxPath& path) noexcept {
    struct stat st{};
    return ::stat(path.data(), &st) == 0 && S_ISDIR(st.st_mode);
}

void close_fd(int& fd) noexcept {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

HalError from_errno(int err) noexcept {
    switch (err) {
        case ENOENT:
        case ENODEV:
        case ENXIO:
            return HalError::kNotFound;
        case EINVAL:
            return HalError::kInvalidArgument;
        case EBUSY:
        case EAGAIN:
            return HalError::kNotReady;
        case ETIMEDOUT:
            return HalError::kTimeout;
        default:
            return HalError::kIo;
    }
}

/// A sysfs attribute's text (short), NUL-terminated.
using AttrText = std::array<char, 48>;

Status<HalError> read_text(const LinuxPath& path, AttrText& buf) noexcept {
    const int fd = ::open(path.data(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return make_error(from_errno(errno));
    }
    const ssize_t n = ::read(fd, buf.data(), buf.size() - 1);
    ::close(fd);
    if (n <= 0) {
        return make_error(HalError::kIo);
    }
    buf.at(static_cast<std::size_t>(n)) = '\0';
    return Ok{};
}

Result<std::int64_t, HalError> read_int(const LinuxPath& path) noexcept {
    AttrText buf{};
    const auto r = read_text(path, buf);
    if (!r) {
        return make_error(r.error());
    }
    char* end = nullptr;
    errno = 0;
    const long long v = std::strtoll(buf.data(), &end, 10);
    if (end == buf.data() || errno != 0) {
        return make_error(HalError::kIo);
    }
    return static_cast<std::int64_t>(v);
}

Result<double, HalError> read_double(const LinuxPath& path) noexcept {
    AttrText buf{};
    const auto r = read_text(path, buf);
    if (!r) {
        return make_error(r.error());
    }
    char* end = nullptr;
    const double v = std::strtod(buf.data(), &end);
    if (end == buf.data()) {
        return make_error(HalError::kIo);
    }
    return v;
}

Status<HalError> write_text(const LinuxPath& path, const char* text) noexcept {
    // O_TRUNC: sysfs ignores it, a regular file (tests) needs it.
    const int fd = ::open(path.data(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0) {
        return make_error(from_errno(errno));
    }
    const std::size_t len = std::strlen(text);
    const ssize_t n = ::write(fd, text, len);
    const int err = errno;
    ::close(fd);
    if (n < 0 || static_cast<std::size_t>(n) != len) {
        return make_error(n < 0 ? from_errno(err) : HalError::kIo);
    }
    return Ok{};
}

}  // namespace

// ---------------------------------------------------------------------------
// Request builders
// ---------------------------------------------------------------------------
namespace detail {

void fill_line_config(gpio_v2_line_config& cfg, GpioMode mode, bool active_low) noexcept {
    cfg = gpio_v2_line_config{};
    std::uint64_t flags =
        (mode == GpioMode::kOutput) ? GPIO_V2_LINE_FLAG_OUTPUT : GPIO_V2_LINE_FLAG_INPUT;
    if (active_low) {
        flags |= GPIO_V2_LINE_FLAG_ACTIVE_LOW;
    }
    cfg.flags = flags;
    if (mode == GpioMode::kOutput) {
        // Start inactive: an output never powers up "on" by accident.
        cfg.num_attrs = 1;
        cfg.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
        cfg.attrs[0].attr.values = 0;
        cfg.attrs[0].mask = 1;
    }
}

void fill_line_request(gpio_v2_line_request& req, std::uint32_t offset, GpioMode mode,
                       bool active_low) noexcept {
    req = gpio_v2_line_request{};
    req.offsets[0] = offset;
    req.num_lines = 1;
    static constexpr std::array<char, 7> kConsumer{"airoxr"};
    std::memcpy(static_cast<void*>(req.consumer), kConsumer.data(), kConsumer.size());
    fill_line_config(req.config, mode, active_low);
}

std::size_t fill_i2c_msgs(std::array<i2c_msg, 2>& msgs, std::uint16_t addr,
                          Span<const std::uint8_t> tx, Span<std::uint8_t> rx) noexcept {
    msgs = {};
    std::size_t n = 0;
    if (!tx.empty()) {
        i2c_msg& m = msgs.at(n++);
        m.addr = addr;
        m.flags = 0;
        m.len = static_cast<__u16>(tx.size());
        // The kernel does not write to a write message's buffer.
        m.buf = const_cast<__u8*>(tx.data());  // NOLINT(cppcoreguidelines-pro-type-const-cast)
    }
    if (!rx.empty()) {
        i2c_msg& m = msgs.at(n++);
        m.addr = addr;
        m.flags = I2C_M_RD;
        m.len = static_cast<__u16>(rx.size());
        m.buf = rx.data();
    }
    return n;
}

// tx, then rx: the order of the kernel's struct.
// NOLINTBEGIN(bugprone-easily-swappable-parameters,readability-non-const-parameter)
void fill_spi_transfer(spi_ioc_transfer& xfer, const std::uint8_t* tx, std::uint8_t* rx,
                       std::size_t len, std::uint32_t speed_hz) noexcept {
    // NOLINTEND(bugprone-easily-swappable-parameters,readability-non-const-parameter)
    xfer = spi_ioc_transfer{};
    // The ioctl takes buffer addresses as 64-bit integers.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
    xfer.tx_buf = static_cast<__u64>(reinterpret_cast<std::uintptr_t>(tx));
    xfer.rx_buf = static_cast<__u64>(reinterpret_cast<std::uintptr_t>(rx));
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    xfer.len = static_cast<__u32>(len);
    xfer.speed_hz = speed_hz;
    xfer.bits_per_word = 8;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// GPIO
// ---------------------------------------------------------------------------
LinuxGpio::LinuxGpio(const char* chip_path, std::uint32_t offset, bool active_low) noexcept
    : offset_(offset), active_low_(active_low) {
    (void)copy_path(chip_path_, chip_path);
}

LinuxGpio::~LinuxGpio() {
    close_fd(line_fd_);
}

Status<HalError> LinuxGpio::open(GpioMode mode) noexcept {
    if (chip_path_.at(0) == '\0') {
        return make_error(HalError::kInvalidArgument);
    }
    close_fd(line_fd_);
    const int chip = ::open(chip_path_.data(), O_RDWR | O_CLOEXEC);
    if (chip < 0) {
        return make_error(from_errno(errno));
    }
    gpio_v2_line_request req{};
    detail::fill_line_request(req, offset_, mode, active_low_);
    const int rc = ::ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req);
    const int err = errno;
    ::close(chip);
    if (rc < 0) {
        return make_error(from_errno(err));
    }
    line_fd_ = req.fd;
    return Ok{};
}

Status<HalError> LinuxGpio::configure(GpioMode mode) noexcept {
    if (line_fd_ < 0) {
        return make_error(HalError::kNotReady);
    }
    gpio_v2_line_config cfg{};
    detail::fill_line_config(cfg, mode, active_low_);
    if (::ioctl(line_fd_, GPIO_V2_LINE_SET_CONFIG_IOCTL, &cfg) < 0) {
        return make_error(from_errno(errno));
    }
    return Ok{};
}

Status<HalError> LinuxGpio::set(bool active) noexcept {
    if (line_fd_ < 0) {
        return make_error(HalError::kNotReady);
    }
    gpio_v2_line_values v{};
    v.mask = 1;
    v.bits = active ? 1 : 0;
    if (::ioctl(line_fd_, GPIO_V2_LINE_SET_VALUES_IOCTL, &v) < 0) {
        return make_error(from_errno(errno));
    }
    return Ok{};
}

Result<bool, HalError> LinuxGpio::get() noexcept {
    if (line_fd_ < 0) {
        return make_error(HalError::kNotReady);
    }
    gpio_v2_line_values v{};
    v.mask = 1;
    if (::ioctl(line_fd_, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) < 0) {
        return make_error(from_errno(errno));
    }
    return (v.bits & 1U) != 0;
}

// ---------------------------------------------------------------------------
// PWM (sysfs)
// ---------------------------------------------------------------------------
// sysfs order: chip, then channel.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
LinuxPwm::LinuxPwm(const char* sysfs_root, unsigned chip, unsigned channel) noexcept
    : channel_(channel) {
    if (sysfs_root == nullptr) {
        return;
    }
    const int a =
        std::snprintf(chip_dir_.data(), chip_dir_.size(), "%s/pwmchip%u", sysfs_root, chip);
    const int b = std::snprintf(channel_dir_.data(), channel_dir_.size(), "%s/pwm%u",
                                chip_dir_.data(), channel);
    if (a <= 0 || b <= 0 || static_cast<std::size_t>(b) >= channel_dir_.size()) {
        chip_dir_.at(0) = '\0';
    }
}

Status<HalError> LinuxPwm::open() noexcept {
    if (chip_dir_.at(0) == '\0') {
        return make_error(HalError::kInvalidArgument);
    }
    if (!is_dir(chip_dir_)) {
        return make_error(HalError::kNotFound);
    }
    if (!is_dir(channel_dir_)) {
        LinuxPath path{};
        std::array<char, 16> num{};
        if (std::snprintf(num.data(), num.size(), "%u", channel_) <= 0) {
            return make_error(HalError::kInvalidArgument);
        }
        if (!join(path, chip_dir_, "export")) {
            return make_error(HalError::kInvalidArgument);
        }
        auto r = write_text(path, num.data());
        if (!r) {
            return r;
        }
        if (!is_dir(channel_dir_)) {
            return make_error(HalError::kNotReady);
        }
    }
    open_ = true;
    return Ok{};
}

Status<HalError> LinuxPwm::write_attr(const char* attr, std::uint64_t value) noexcept {
    LinuxPath path{};
    if (!join(path, channel_dir_, attr)) {
        return make_error(HalError::kInvalidArgument);
    }
    std::array<char, 24> text{};
    if (std::snprintf(text.data(), text.size(), "%" PRIu64, value) <= 0) {
        return make_error(HalError::kInvalidArgument);
    }
    return write_text(path, text.data());
}

Status<HalError> LinuxPwm::set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept {
    if (!open_) {
        return make_error(HalError::kNotReady);
    }
    if (period_ns == 0 || pulse_ns > period_ns) {
        return make_error(HalError::kInvalidArgument);
    }
    // The kernel refuses a period shorter than the current duty cycle, so
    // shrink the duty cycle first when it is above the new period.
    const bool duty_first = pulse_ns_ > period_ns;
    if (duty_first) {
        auto r = write_attr("duty_cycle", pulse_ns);
        if (!r) {
            return r;
        }
    }
    auto r = write_attr("period", period_ns);
    if (!r) {
        return r;
    }
    if (!duty_first) {
        r = write_attr("duty_cycle", pulse_ns);
        if (!r) {
            return r;
        }
    }
    pulse_ns_ = pulse_ns;
    if (!enabled_) {
        r = write_attr("enable", 1);
        if (!r) {
            return r;
        }
        enabled_ = true;
    }
    return Ok{};
}

// ---------------------------------------------------------------------------
// I2C
// ---------------------------------------------------------------------------
LinuxI2c::LinuxI2c(const char* dev_path) noexcept {
    (void)copy_path(path_, dev_path);
}

LinuxI2c::~LinuxI2c() {
    close_fd(fd_);
}

Status<HalError> LinuxI2c::open() noexcept {
    if (path_.at(0) == '\0') {
        return make_error(HalError::kInvalidArgument);
    }
    close_fd(fd_);
    fd_ = ::open(path_.data(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        return make_error(from_errno(errno));
    }
    return Ok{};
}

Status<HalError> LinuxI2c::write_read(std::uint16_t addr, Span<const std::uint8_t> tx,
                                      Span<std::uint8_t> rx) noexcept {
    if (fd_ < 0) {
        return make_error(HalError::kNotReady);
    }
    if (addr > 0x7F || tx.size() > 0xFFFF || rx.size() > 0xFFFF) {
        return make_error(HalError::kInvalidArgument);
    }
    std::array<i2c_msg, 2> msgs{};
    const std::size_t n = detail::fill_i2c_msgs(msgs, addr, tx, rx);
    if (n == 0) {
        return make_error(HalError::kInvalidArgument);
    }
    i2c_rdwr_ioctl_data data{};
    data.msgs = msgs.data();
    data.nmsgs = static_cast<__u32>(n);
    if (::ioctl(fd_, I2C_RDWR, &data) < 0) {
        return make_error(from_errno(errno));
    }
    return Ok{};
}

// ---------------------------------------------------------------------------
// SPI
// ---------------------------------------------------------------------------
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
LinuxSpi::LinuxSpi(const char* dev_path, std::uint8_t mode, std::uint32_t speed_hz) noexcept
    : mode_(mode), speed_hz_(speed_hz) {
    (void)copy_path(path_, dev_path);
}

LinuxSpi::~LinuxSpi() {
    close_fd(fd_);
}

Status<HalError> LinuxSpi::open() noexcept {
    if (path_.at(0) == '\0' || mode_ > 3 || speed_hz_ == 0) {
        return make_error(HalError::kInvalidArgument);
    }
    close_fd(fd_);
    fd_ = ::open(path_.data(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        return make_error(from_errno(errno));
    }
    std::uint8_t mode = mode_;
    std::uint32_t speed = speed_hz_;
    if (::ioctl(fd_, SPI_IOC_WR_MODE, &mode) < 0 ||
        ::ioctl(fd_, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0) {
        const int err = errno;
        close_fd(fd_);
        return make_error(from_errno(err));
    }
    return Ok{};
}

Status<HalError> LinuxSpi::transceive(Span<const std::uint8_t> tx, Span<std::uint8_t> rx) noexcept {
    if (fd_ < 0) {
        return make_error(HalError::kNotReady);
    }
    const std::size_t len = tx.size() > rx.size() ? tx.size() : rx.size();
    if (len == 0 || len > kMaxTransfer) {
        return make_error(HalError::kInvalidArgument);
    }
    std::array<std::uint8_t, kMaxTransfer> txbuf{};
    std::array<std::uint8_t, kMaxTransfer> rxbuf{};
    if (!tx.empty()) {
        std::memcpy(txbuf.data(), tx.data(), tx.size());
    }
    spi_ioc_transfer xfer{};
    detail::fill_spi_transfer(xfer, txbuf.data(), rxbuf.data(), len, speed_hz_);
    if (::ioctl(fd_, SPI_IOC_MESSAGE(1), &xfer) < 0) {
        return make_error(from_errno(errno));
    }
    if (!rx.empty()) {
        std::memcpy(rx.data(), rxbuf.data(), rx.size());
    }
    return Ok{};
}

// ---------------------------------------------------------------------------
// UART
// ---------------------------------------------------------------------------
namespace {

bool baud_constant(std::uint32_t baud, speed_t& out) noexcept {
    struct Entry {
        std::uint32_t baud;
        speed_t constant;
    };
    static constexpr std::array<Entry, 10> kTable{
        Entry{9600, B9600},       Entry{19200, B19200},   Entry{38400, B38400},
        Entry{57600, B57600},     Entry{115200, B115200}, Entry{230400, B230400},
        Entry{460800, B460800},   Entry{921600, B921600}, Entry{1000000, B1000000},
        Entry{2000000, B2000000},
    };
    for (const Entry& e : kTable) {
        if (e.baud == baud) {
            out = e.constant;
            return true;
        }
    }
    return false;
}

}  // namespace

LinuxUart::LinuxUart(const char* dev_path, std::uint32_t baud) noexcept : baud_(baud) {
    (void)copy_path(path_, dev_path);
}

LinuxUart::~LinuxUart() {
    close_fd(fd_);
}

Status<HalError> LinuxUart::open() noexcept {
    speed_t speed = B0;
    if (path_.at(0) == '\0' || !baud_constant(baud_, speed)) {
        return make_error(HalError::kInvalidArgument);
    }
    close_fd(fd_);
    fd_ = ::open(path_.data(), O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd_ < 0) {
        return make_error(from_errno(errno));
    }
    termios tio{};
    if (::tcgetattr(fd_, &tio) < 0) {
        const int err = errno;
        close_fd(fd_);
        return make_error(from_errno(err));
    }
    ::cfmakeraw(&tio);
    tio.c_cflag |= CLOCAL | CREAD;
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    if (::cfsetispeed(&tio, speed) < 0 || ::cfsetospeed(&tio, speed) < 0 ||
        ::tcsetattr(fd_, TCSANOW, &tio) < 0) {
        const int err = errno;
        close_fd(fd_);
        return make_error(from_errno(err));
    }
    return Ok{};
}

Status<HalError> LinuxUart::write(Span<const std::uint8_t> data) noexcept {
    if (fd_ < 0) {
        return make_error(HalError::kNotReady);
    }
    std::size_t done = 0;
    while (done < data.size()) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        const std::uint8_t* rest = data.data() + done;
        const ssize_t n = ::write(fd_, rest, data.size() - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return make_error(from_errno(errno));
        }
        done += static_cast<std::size_t>(n);
    }
    return Ok{};
}

Result<std::size_t, HalError> LinuxUart::read(Span<std::uint8_t> out,
                                              std::int64_t timeout_ns) noexcept {
    if (fd_ < 0) {
        return make_error(HalError::kNotReady);
    }
    if (out.empty() || timeout_ns < 0) {
        return make_error(HalError::kInvalidArgument);
    }
    pollfd pfd{};
    pfd.fd = fd_;
    pfd.events = POLLIN;
    const std::int64_t ms64 = (timeout_ns + 999'999) / 1'000'000;
    const int ms = ms64 > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<int>(ms64);
    int rc = ::poll(&pfd, 1, ms);
    while (rc < 0 && errno == EINTR) {
        rc = ::poll(&pfd, 1, ms);
    }
    if (rc < 0) {
        return make_error(from_errno(errno));
    }
    if (rc == 0) {
        return make_error(HalError::kTimeout);
    }
    const ssize_t n = ::read(fd_, out.data(), out.size());
    if (n < 0) {
        return make_error(from_errno(errno));
    }
    if (n == 0) {
        return make_error(HalError::kTimeout);
    }
    return static_cast<std::size_t>(n);
}

// ---------------------------------------------------------------------------
// Encoder (counter subsystem)
// ---------------------------------------------------------------------------
LinuxCounterEncoder::LinuxCounterEncoder(const char* count_path, double rad_per_count) noexcept
    : rad_per_count_(rad_per_count) {
    (void)copy_path(path_, count_path);
}

Status<HalError> LinuxCounterEncoder::open() noexcept {
    if (path_.at(0) == '\0' || !(rad_per_count_ > 0)) {
        return make_error(HalError::kInvalidArgument);
    }
    const auto r = read_int(path_);
    if (!r) {
        return make_error(r.error());
    }
    open_ = true;
    return Ok{};
}

Result<double, HalError> LinuxCounterEncoder::position_rad() noexcept {
    if (!open_) {
        return make_error(HalError::kNotReady);
    }
    const auto r = read_int(path_);
    if (!r) {
        return make_error(r.error());
    }
    return static_cast<double>(r.value()) * rad_per_count_;
}

// ---------------------------------------------------------------------------
// IMU (IIO)
// ---------------------------------------------------------------------------
LinuxIioImu::LinuxIioImu(const char* device_dir) noexcept {
    (void)copy_path(dir_, device_dir);
}

Status<HalError> LinuxIioImu::open() noexcept {
    if (dir_.at(0) == '\0') {
        return make_error(HalError::kInvalidArgument);
    }
    if (!is_dir(dir_)) {
        return make_error(HalError::kNotFound);
    }
    LinuxPath path{};
    if (!join(path, dir_, "in_accel_scale")) {
        return make_error(HalError::kInvalidArgument);
    }
    auto a = read_double(path);
    if (!join(path, dir_, "in_anglvel_scale")) {
        return make_error(HalError::kInvalidArgument);
    }
    auto g = read_double(path);
    if (!a || !g) {
        return make_error(HalError::kNotFound);
    }
    accel_scale_ = a.value();
    gyro_scale_ = g.value();
    open_ = true;
    const auto first = read();
    if (!first) {
        open_ = false;
        return make_error(first.error());
    }
    return Ok{};
}

Result<ImuSample, HalError> LinuxIioImu::read() noexcept {
    if (!open_) {
        return make_error(HalError::kNotReady);
    }
    static constexpr std::array<const char*, 3> kAccel{
        "in_accel_x_raw",
        "in_accel_y_raw",
        "in_accel_z_raw",
    };
    static constexpr std::array<const char*, 3> kGyro{
        "in_anglvel_x_raw",
        "in_anglvel_y_raw",
        "in_anglvel_z_raw",
    };
    ImuSample s;
    LinuxPath path{};
    for (std::size_t i = 0; i < 3; ++i) {
        if (!join(path, dir_, kAccel.at(i))) {
            return make_error(HalError::kInvalidArgument);
        }
        auto a = read_int(path);
        if (!a) {
            return make_error(a.error());
        }
        s.accel.at(i) = static_cast<double>(a.value()) * accel_scale_;
        if (!join(path, dir_, kGyro.at(i))) {
            return make_error(HalError::kInvalidArgument);
        }
        auto g = read_int(path);
        if (!g) {
            return make_error(g.error());
        }
        s.gyro.at(i) = static_cast<double>(g.value()) * gyro_scale_;
    }
    return s;
}

}  // namespace airoxr::hal
// NOLINTEND(cppcoreguidelines-pro-type-vararg,cppcoreguidelines-pro-type-union-access)
