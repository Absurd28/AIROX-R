// SPDX-License-Identifier: Apache-2.0
// A very small test harness. No exceptions, no RTTI, no downloads: the tests
// build with the same flags as Core. Each test binary returns non-zero if any
// CHECK failed, which is all CTest needs.
#pragma once

#include <cstdio>
#include <cstring>

namespace airoxr::test {

inline int& failures() {
    static int count = 0;
    return count;
}

inline void report(bool ok, const char* expr, const char* file, int line) {
    if (!ok) {
        ++failures();
        std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expr);
    }
}

inline int finish(const char* name) {
    if (failures() == 0) {
        std::printf("%s: all checks passed\n", name);
        return 0;
    }
    std::fprintf(stderr, "%s: %d check(s) failed\n", name, failures());
    return 1;
}

}  // namespace airoxr::test

#define CHECK(expr) ::airoxr::test::report(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define CHECK_STREQ(a, b) \
    ::airoxr::test::report(std::strcmp((a), (b)) == 0, #a " == " #b, __FILE__, __LINE__)
