// SPDX-License-Identifier: Apache-2.0
// Fixed-capacity string and vector. They never allocate, so messages built from
// them can be used on Nano and Space, where there is no heap after start-up.
// Operations that would exceed the capacity return false instead of throwing.
#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <type_traits>

namespace airoxr {

template <std::size_t N>
class FixedString {
  public:
    constexpr FixedString() noexcept = default;

    /// Replace the contents with len bytes from s. False (and unchanged) if len > N.
    [[nodiscard]] bool assign(const char* s, std::size_t len) noexcept {
        if (len > N || (len > 0 && s == nullptr)) {
            return false;
        }
        if (len > 0) {
            std::memcpy(data_.data(), s, len);
        }
        size_ = len;
        data_.at(len) = '\0';
        return true;
    }
    [[nodiscard]] bool assign(const char* s) noexcept {
        return assign(s, (s == nullptr) ? 0 : std::strlen(s));
    }

    /// Append len bytes from s. False (and unchanged) if the result would exceed N.
    [[nodiscard]] bool append(const char* s, std::size_t len) noexcept {
        if (len > N - size_ || (len > 0 && s == nullptr)) {
            return false;
        }
        if (len > 0) {
            std::memcpy(std::next(data_.data(), static_cast<std::ptrdiff_t>(size_)), s, len);
        }
        size_ += len;
        data_.at(size_) = '\0';
        return true;
    }
    [[nodiscard]] bool append(const char* s) noexcept {
        return append(s, (s == nullptr) ? 0 : std::strlen(s));
    }
    [[nodiscard]] bool push_back(char c) noexcept { return append(&c, 1); }
    void clear() noexcept {
        size_ = 0;
        data_.at(0) = '\0';
    }

    [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }
    [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] const char* data() const noexcept { return data_.data(); }
    [[nodiscard]] const char* c_str() const noexcept { return data_.data(); }

    friend bool operator==(const FixedString& a, const FixedString& b) noexcept {
        return a.size_ == b.size_ && std::memcmp(a.data_.data(), b.data_.data(), a.size_) == 0;
    }
    friend bool operator!=(const FixedString& a, const FixedString& b) noexcept {
        return !(a == b);
    }
    friend bool operator==(const FixedString& a, const char* b) noexcept {
        const std::size_t n = (b == nullptr) ? 0 : std::strlen(b);
        return a.size_ == n && (n == 0 || std::memcmp(a.data_.data(), b, n) == 0);
    }
    friend bool operator!=(const FixedString& a, const char* b) noexcept { return !(a == b); }

  private:
    std::array<char, N + 1> data_{};
    std::size_t size_ = 0;
};

template <typename T, std::size_t N>
class FixedVector {
    static_assert(std::is_default_constructible_v<T>, "FixedVector needs default-constructible T");

  public:
    using value_type = T;

    constexpr FixedVector() noexcept = default;

    [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }
    [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }

    /// Element access. Precondition: i < size().
    T& operator[](std::size_t i) noexcept { return items_[i]; }
    const T& operator[](std::size_t i) const noexcept { return items_[i]; }

    T* begin() noexcept { return items_.data(); }
    T* end() noexcept { return items_.data() + size_; }
    const T* begin() const noexcept { return items_.data(); }
    const T* end() const noexcept { return items_.data() + size_; }

    /// Grow with default values or shrink. False (and unchanged) if n > N.
    [[nodiscard]] bool resize(std::size_t n) noexcept {
        if (n > N) {
            return false;
        }
        for (std::size_t i = n; i < size_; ++i) {
            items_[i] = T{};
        }
        size_ = n;
        return true;
    }

    [[nodiscard]] bool push_back(const T& value) noexcept {
        if (size_ >= N) {
            return false;
        }
        items_[size_] = value;
        ++size_;
        return true;
    }

    void clear() noexcept { (void)resize(0); }

    friend bool operator==(const FixedVector& a, const FixedVector& b) noexcept {
        if (a.size_ != b.size_) {
            return false;
        }
        for (std::size_t i = 0; i < a.size_; ++i) {
            if (!(a.items_[i] == b.items_[i])) {
                return false;
            }
        }
        return true;
    }
    friend bool operator!=(const FixedVector& a, const FixedVector& b) noexcept {
        return !(a == b);
    }

  private:
    std::array<T, N> items_{};
    std::size_t size_ = 0;
};

}  // namespace airoxr
