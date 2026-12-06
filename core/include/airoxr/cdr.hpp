// SPDX-License-Identifier: Apache-2.0
// CDR (XCDR1, little-endian) encoding as used by ROS 2, over a caller's buffer.
//
// Wire format:
//   - A 4-byte encapsulation header: 00 01 00 00 (CDR, little-endian).
//   - Primitives are aligned to their own size, counted from after the header.
//   - bool is one byte (0 or 1).
//   - A string is a uint32 length that includes the terminating NUL, then the
//     bytes, then the NUL.
//   - A fixed array has no length prefix. A sequence has a uint32 element count.
//
// CdrWriter and CdrReader never allocate and never throw. The first error is
// kept ("sticky") and later calls do nothing, so generated encode()/decode()
// code stays straight-line; check finish() once at the end.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "airoxr/msg_containers.hpp"
#include "airoxr/result.hpp"

namespace airoxr {

enum class CdrError : std::uint8_t {
    kBufferFull,     ///< Output buffer too small.
    kTruncated,      ///< Input ended early (or a count exceeds the remaining input).
    kBadHeader,      ///< Not a little-endian CDR encapsulation header.
    kBoundExceeded,  ///< A string or sequence is longer than its bound or capacity.
    kBadString,      ///< A string length of zero or a missing NUL terminator.
};

const char* to_string(CdrError error) noexcept;

inline constexpr std::size_t kCdrHeaderSize = 4;

class CdrWriter {
  public:
    CdrWriter(std::uint8_t* buffer, std::size_t capacity) noexcept : buf_(buffer), cap_(capacity) {
        if (buf_ == nullptr || cap_ < kCdrHeaderSize) {
            fail(CdrError::kBufferFull);
            return;
        }
        *at(0) = 0x00;
        *at(1) = 0x01;
        *at(2) = 0x00;
        *at(3) = 0x00;
        pos_ = kCdrHeaderSize;
    }

    /// Write a bool, integer or floating-point value.
    template <typename T>
    void write(T value) noexcept {
        static_assert(std::is_arithmetic_v<T>, "write() takes primitive values");
        if constexpr (std::is_same_v<T, bool>) {
            put<1>(value ? 1U : 0U);
        } else if constexpr (std::is_floating_point_v<T>) {
            static_assert(sizeof(T) == 4 || sizeof(T) == 8, "float32 and float64 only");
            using Bits = std::conditional_t<sizeof(T) == 4, std::uint32_t, std::uint64_t>;
            Bits bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            put<sizeof(T)>(bits);
        } else {
            put<sizeof(T)>(static_cast<std::make_unsigned_t<T>>(value));
        }
    }

    /// Write a string. bound is the .msg bound (0 = unbounded).
    template <typename S>
    void write_string(const S& s, std::size_t bound) noexcept {
        const std::size_t len = s.size();
        if (bound != 0 && len > bound) {
            fail(CdrError::kBoundExceeded);
            return;
        }
        if (len >= UINT32_MAX) {
            fail(CdrError::kBufferFull);
            return;
        }
        write(static_cast<std::uint32_t>(len + 1));
        put_bytes(s.data(), len);
        put<1>(0U);
    }

    /// Write a sequence's element count. bound is the .msg bound (0 = unbounded).
    void write_count(std::size_t count, std::size_t bound) noexcept {
        if (bound != 0 && count > bound) {
            fail(CdrError::kBoundExceeded);
            return;
        }
        if (count > UINT32_MAX) {
            fail(CdrError::kBufferFull);
            return;
        }
        write(static_cast<std::uint32_t>(count));
    }

    [[nodiscard]] bool ok() const noexcept { return !failed_; }
    void fail(CdrError e) noexcept {
        if (!failed_) {
            failed_ = true;
            error_ = e;
        }
    }

    /// Bytes written, including the header, or the first error.
    [[nodiscard]] Result<std::size_t, CdrError> finish() const noexcept {
        if (failed_) {
            return make_error(error_);
        }
        return pos_;
    }

  private:
    // The only place the writer indexes its buffer; every caller checks the bounds first.
    std::uint8_t* at(std::size_t i) noexcept {
        return buf_ + i;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }

    void align(std::size_t n) noexcept {
        const std::size_t offset = (pos_ - kCdrHeaderSize) % n;
        if (offset == 0) {
            return;
        }
        const std::size_t pad = n - offset;
        if (!reserve(pad)) {
            return;
        }
        std::memset(at(pos_), 0, pad);
        pos_ += pad;
    }

    bool reserve(std::size_t n) noexcept {
        if (failed_) {
            return false;
        }
        if (cap_ - pos_ < n) {
            fail(CdrError::kBufferFull);
            return false;
        }
        return true;
    }

    template <std::size_t Size, typename U>
    void put(U value) noexcept {
        align(Size);
        if (!reserve(Size)) {
            return;
        }
        const auto wide = static_cast<std::uint64_t>(value);
        for (std::size_t i = 0; i < Size; ++i) {
            *at(pos_ + i) = static_cast<std::uint8_t>((wide >> (8U * i)) & 0xFFU);
        }
        pos_ += Size;
    }

    void put_bytes(const char* p, std::size_t n) noexcept {
        if (n == 0 || !reserve(n)) {
            return;
        }
        std::memcpy(at(pos_), p, n);
        pos_ += n;
    }

    std::uint8_t* buf_;
    std::size_t cap_;
    std::size_t pos_ = 0;
    bool failed_ = false;
    CdrError error_ = CdrError::kBufferFull;
};

class CdrReader {
  public:
    CdrReader(const std::uint8_t* data, std::size_t size) noexcept : buf_(data), len_(size) {
        if (buf_ == nullptr || len_ < kCdrHeaderSize) {
            fail(CdrError::kTruncated);
            return;
        }
        if (*at(0) != 0x00 || *at(1) != 0x01) {
            fail(CdrError::kBadHeader);
            return;
        }
        pos_ = kCdrHeaderSize;
    }

    /// Read a bool, integer or floating-point value. On error, out is left unchanged.
    template <typename T>
    void read(T& out) noexcept {
        static_assert(std::is_arithmetic_v<T>, "read() takes primitive values");
        if constexpr (std::is_same_v<T, bool>) {
            std::uint64_t v = 0;
            if (get(1, v)) {
                out = (v != 0);
            }
        } else if constexpr (std::is_floating_point_v<T>) {
            using Bits = std::conditional_t<sizeof(T) == 4, std::uint32_t, std::uint64_t>;
            std::uint64_t v = 0;
            if (get(sizeof(T), v)) {
                const auto bits = static_cast<Bits>(v);
                std::memcpy(&out, &bits, sizeof(out));
            }
        } else {
            std::uint64_t v = 0;
            if (get(sizeof(T), v)) {
                out = static_cast<T>(static_cast<std::make_unsigned_t<T>>(v));
            }
        }
    }

    /// Read a string into std::string or FixedString. bound is the .msg bound (0 = unbounded).
    template <typename S>
    void read_string(S& out, std::size_t bound) noexcept {
        std::uint32_t n = 0;
        read(n);
        if (failed_) {
            return;
        }
        if (n == 0) {
            fail(CdrError::kBadString);
            return;
        }
        if (n > remaining()) {
            fail(CdrError::kTruncated);
            return;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes viewed as chars
        const auto* chars = reinterpret_cast<const char*>(at(pos_));
        if (*at(pos_ + n - 1) != 0) {
            fail(CdrError::kBadString);
            return;
        }
        const std::size_t len = n - 1;
        if ((bound != 0 && len > bound) || !msg_assign(out, chars, len)) {
            fail(CdrError::kBoundExceeded);
            return;
        }
        pos_ += n;
    }

    /// Read a sequence count. Fails if it exceeds the bound or the remaining input
    /// (every element takes at least one byte), so a corrupt count cannot cause a
    /// huge allocation.
    void read_count(std::size_t& count, std::size_t bound) noexcept {
        std::uint32_t n = 0;
        read(n);
        if (failed_) {
            return;
        }
        if (bound != 0 && n > bound) {
            fail(CdrError::kBoundExceeded);
            return;
        }
        if (n > remaining()) {
            fail(CdrError::kTruncated);
            return;
        }
        count = n;
    }

    [[nodiscard]] bool ok() const noexcept { return !failed_; }
    void fail(CdrError e) noexcept {
        if (!failed_) {
            failed_ = true;
            error_ = e;
        }
    }
    [[nodiscard]] std::size_t remaining() const noexcept { return len_ - pos_; }

    [[nodiscard]] Status<CdrError> finish() const noexcept {
        if (failed_) {
            return make_error(error_);
        }
        return Ok{};
    }

  private:
    // The only place the reader indexes its input; every caller checks the bounds first.
    [[nodiscard]] const std::uint8_t* at(std::size_t i) const noexcept {
        return buf_ + i;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }

    bool get(std::size_t size, std::uint64_t& out) noexcept {
        if (failed_) {
            return false;
        }
        const std::size_t offset = (pos_ - kCdrHeaderSize) % size;
        const std::size_t pad = (offset == 0) ? 0 : size - offset;
        if (remaining() < pad + size) {
            fail(CdrError::kTruncated);
            return false;
        }
        pos_ += pad;
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < size; ++i) {
            v |= static_cast<std::uint64_t>(*at(pos_ + i)) << (8U * i);
        }
        pos_ += size;
        out = v;
        return true;
    }

    const std::uint8_t* buf_;
    std::size_t len_;
    std::size_t pos_ = 0;
    bool failed_ = false;
    CdrError error_ = CdrError::kTruncated;
};

/// Encode a generated message into buffer. Returns the number of bytes written.
template <typename Msg>
Result<std::size_t, CdrError> serialize(const Msg& msg, std::uint8_t* buffer,
                                        std::size_t capacity) noexcept {
    CdrWriter w(buffer, capacity);
    encode(w, msg);
    return w.finish();
}

/// Decode a generated message from data. On error, msg may be partly filled.
template <typename Msg>
Status<CdrError> deserialize(const std::uint8_t* data, std::size_t size, Msg& msg) noexcept {
    CdrReader r(data, size);
    decode(r, msg);
    return r.finish();
}

}  // namespace airoxr
