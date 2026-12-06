// SPDX-License-Identifier: Apache-2.0
// Span<T>: a pointer and a length, for storage the caller owns (C++17 has no
// std::span). Indexing is not bounds-checked; callers loop to size().
#pragma once

#include <array>
#include <cstddef>
#include <type_traits>

namespace airoxr {

template <typename T>
class Span {
  public:
    constexpr Span() noexcept = default;
    constexpr Span(T* data, std::size_t size) noexcept : data_(data), size_(size) {}
    // Implicit on purpose, like std::span: an array converts to a view of itself.
    template <std::size_t N>
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor,google-explicit-constructor)
    constexpr Span(std::array<std::remove_const_t<T>, N>& a) noexcept : data_(a.data()), size_(N) {}
    template <std::size_t N, typename U = T, typename = std::enable_if_t<std::is_const_v<U>>>
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor,google-explicit-constructor)
    constexpr Span(const std::array<std::remove_const_t<T>, N>& a) noexcept
        : data_(a.data()), size_(N) {}

    [[nodiscard]] constexpr T* data() const noexcept { return data_; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
    [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }

    constexpr T& operator[](std::size_t i) const noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        return data_[i];
    }
    [[nodiscard]] constexpr T* begin() const noexcept { return data_; }
    [[nodiscard]] constexpr T* end() const noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        return data_ + size_;
    }

  private:
    T* data_ = nullptr;
    std::size_t size_ = 0;
};

}  // namespace airoxr
