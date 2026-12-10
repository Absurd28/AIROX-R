// SPDX-License-Identifier: Apache-2.0
// Result<T, E>: a value or an error, without exceptions.
//
// Core is built with -fno-exceptions so the same code runs on microcontrollers.
// Functions that can fail return a Result instead of throwing. It is a small
// C++17 stand-in for std::expected (C++23), which most MCU toolchains lack.
#pragma once

#include <type_traits>
#include <utility>
#include <variant>

namespace airoxr {

/// Wraps an error so Result's constructor can tell it apart from a value.
template <typename E>
struct Err {
    E error;
};

template <typename E>
constexpr Err<std::decay_t<E>> make_error(E&& error) {
    return Err<std::decay_t<E>>{std::forward<E>(error)};
}

/// Empty value for operations that only succeed or fail.
struct Ok {};

template <typename T, typename E>
class [[nodiscard]] Result {
    static_assert(!std::is_reference_v<T> && !std::is_reference_v<E>,
                  "Result holds values, not references");

  public:
    // Implicit on purpose: `return value;` and `return make_error(e);` both work.
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor,google-explicit-constructor)
    constexpr Result(T value) : storage_(std::in_place_index<0>, std::move(value)) {}
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor,google-explicit-constructor)
    constexpr Result(Err<E> err) : storage_(std::in_place_index<1>, std::move(err.error)) {}

    [[nodiscard]] constexpr bool has_value() const noexcept { return storage_.index() == 0; }
    constexpr explicit operator bool() const noexcept { return has_value(); }

    /// Pointer to the value, or nullptr when this holds an error.
    [[nodiscard]] constexpr const T* value_if() const noexcept { return std::get_if<0>(&storage_); }
    /// Pointer to the error, or nullptr when this holds a value.
    [[nodiscard]] constexpr const E* error_if() const noexcept { return std::get_if<1>(&storage_); }

    /// The value. Precondition: has_value(). Check first; there is no exception to catch.
    [[nodiscard]] constexpr const T& value() const noexcept { return *value_if(); }
    [[nodiscard]] constexpr T& value() noexcept { return *std::get_if<0>(&storage_); }
    /// The error. Precondition: !has_value().
    [[nodiscard]] constexpr const E& error() const noexcept { return *error_if(); }

    [[nodiscard]] constexpr T value_or(T fallback) const {
        const T* v = value_if();
        return (v != nullptr) ? *v : fallback;
    }

  private:
    std::variant<T, E> storage_;
};

/// Result of an operation that returns nothing on success.
template <typename E>
using Status = Result<Ok, E>;

}  // namespace airoxr
