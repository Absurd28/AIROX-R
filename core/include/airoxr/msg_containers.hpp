// SPDX-License-Identifier: Apache-2.0
// The string and sequence types generated messages use.
//
// With CONFIG_AIROXR_MSG_FIXED_CONTAINERS (Nano and Space by default) they are
// FixedString and FixedVector, which never allocate; unbounded fields get
// CONFIG_AIROXR_MSG_DEFAULT_CAPACITY. Otherwise they are std::string and
// std::vector. Bounds written in the .msg file (string<=N, T[<=N]) are checked
// when encoding and decoding in both cases.
//
// msg_assign, msg_resize and msg_push work on either kind, so code that fills
// messages compiles for every variant.
#pragma once

#include <cstddef>
#include <cstring>

#include "airoxr/config.h"
#include "airoxr/fixed.hpp"

#ifndef CONFIG_AIROXR_MSG_FIXED_CONTAINERS
#include <string>
#include <vector>
#endif

namespace airoxr {

#ifdef CONFIG_AIROXR_MSG_FIXED_CONTAINERS

inline constexpr std::size_t kMsgDefaultCapacity = CONFIG_AIROXR_MSG_DEFAULT_CAPACITY;

/// Bound 0 means unbounded in the .msg file. Cap, when not 0, is the storage
/// msgs/capacities.txt gives that unbounded field instead of the default.
template <std::size_t Bound, std::size_t Cap = 0>
using msg_string = FixedString<(Bound != 0) ? Bound : ((Cap != 0) ? Cap : kMsgDefaultCapacity)>;
template <typename T, std::size_t Bound, std::size_t Cap = 0>
using msg_vector = FixedVector<T, (Bound != 0) ? Bound : ((Cap != 0) ? Cap : kMsgDefaultCapacity)>;

#else

template <std::size_t Bound, std::size_t Cap = 0>
using msg_string = std::string;
template <typename T, std::size_t Bound, std::size_t Cap = 0>
using msg_vector = std::vector<T>;

inline bool msg_assign(std::string& s, const char* p, std::size_t n) {
    s.assign(p, n);
    return true;
}
template <typename T>
bool msg_resize(std::vector<T>& v, std::size_t n) {
    v.resize(n);
    return true;
}
template <typename T>
bool msg_push(std::vector<T>& v, const T& value) {
    v.push_back(value);
    return true;
}

#endif

template <std::size_t N>
bool msg_assign(FixedString<N>& s, const char* p, std::size_t n) noexcept {
    return s.assign(p, n);
}
template <typename T, std::size_t N>
bool msg_resize(FixedVector<T, N>& v, std::size_t n) noexcept {
    return v.resize(n);
}
template <typename T, std::size_t N>
bool msg_push(FixedVector<T, N>& v, const T& value) noexcept {
    return v.push_back(value);
}

/// Set a message string from a C string. False if it does not fit.
template <typename S>
bool msg_set(S& s, const char* text) {
    return msg_assign(s, text, (text == nullptr) ? 0 : std::strlen(text));
}

}  // namespace airoxr
