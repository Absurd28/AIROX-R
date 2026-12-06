// SPDX-License-Identifier: Apache-2.0
// Generated messages: round-trips, bounds and damaged input, for whichever
// container flavour this variant uses (std or fixed).
#include <cstdint>

#include "airoxr/cdr.hpp"
#include "check.hpp"
#include "sample_msgs.hpp"

using airoxr::CdrError;
using airoxr_msgs::msg::ActionRecord;
using airoxr_test_msgs::msg::AllTypes;

namespace {

std::uint8_t g_buf[2048];

template <typename Msg>
void round_trip() {
    Msg in;
    CHECK(airoxr::test::fill_sample(in));
    const auto size = airoxr::serialize(in, g_buf, sizeof(g_buf));
    CHECK(size.has_value());

    Msg out;
    CHECK(!(out == in));
    CHECK(airoxr::deserialize(g_buf, size.value_or(0), out).has_value());
    CHECK(out == in);

    // Every shorter input must fail as truncated, never read past the end.
    bool all_truncated = true;
    for (std::size_t n = 0; n < size.value_or(0); ++n) {
        Msg partial;
        const auto r = airoxr::deserialize(g_buf, n, partial);
        all_truncated = all_truncated && !r.has_value() && r.error() == CdrError::kTruncated;
    }
    CHECK(all_truncated);

    // Every smaller output buffer must fail as full.
    bool all_full = true;
    for (std::size_t n = 0; n < size.value_or(0); ++n) {
        const auto r = airoxr::serialize(in, g_buf, n);
        all_full = all_full && !r.has_value() && r.error() == CdrError::kBufferFull;
    }
    CHECK(all_full);
}

void constants() {
    CHECK(AllTypes::MODE_A == 1);
    CHECK(AllTypes::MOST_NEGATIVE < -9223372036854775807LL);
    CHECK(AllTypes::PI == 3.14159);
    CHECK_STREQ(AllTypes::GREETING, "hi # this is not a comment");
    CHECK(AllTypes::ENABLED);
    CHECK(ActionRecord::DECISION_NEEDS_CONFIRMATION == 1);
}

void bounds_are_enforced() {
    AllTypes m;
    CHECK(airoxr::test::fill_sample(m));
    // string<=8: nine characters do not encode. (Fixed builds refuse at assignment.)
    const bool stored = airoxr::msg_set(m.short_text, "nine char");
    if (stored) {
        const auto r = airoxr::serialize(m, g_buf, sizeof(g_buf));
        CHECK(!r.has_value() && r.error() == CdrError::kBoundExceeded);
    }

    AllTypes n;
    CHECK(airoxr::test::fill_sample(n));
    // int16[<=4]: five elements do not encode.
    bool pushed = true;
    for (int i = 0; i < 3; ++i) {
        pushed = airoxr::msg_push(n.bounded_numbers, static_cast<std::int16_t>(i)) && pushed;
    }
    if (pushed) {
        const auto r = airoxr::serialize(n, g_buf, sizeof(g_buf));
        CHECK(!r.has_value() && r.error() == CdrError::kBoundExceeded);
    }

#ifdef CONFIG_AIROXR_MSG_FIXED_CONTAINERS
    CHECK(!stored);
    CHECK(!pushed);
    // Unbounded fields hold CONFIG_AIROXR_MSG_DEFAULT_CAPACITY elements.
    AllTypes f;
    bool fits = true;
    for (std::size_t i = 0; i < CONFIG_AIROXR_MSG_DEFAULT_CAPACITY; ++i) {
        fits = airoxr::msg_push(f.numbers, static_cast<std::int32_t>(i)) && fits;
    }
    CHECK(fits);
    CHECK(!airoxr::msg_push(f.numbers, 0));
#else
    CHECK(stored);
    CHECK(pushed);
#endif
}

void decoder_enforces_bounds() {
    // A nine-character string on the wire, read into a string<=8 field.
    std::uint8_t buf[32] = {0x00, 0x01, 0x00, 0x00, 10, 0, 0, 0};
    for (int i = 0; i < 9; ++i) {
        buf[8 + i] = static_cast<std::uint8_t>('a' + i);
    }
    buf[17] = 0;
    airoxr::CdrReader r(buf, 18);
    airoxr::msg_string<8> s;
    r.read_string(s, 8);
    CHECK(!r.ok());
    CHECK(r.finish().error() == CdrError::kBoundExceeded);
}

}  // namespace

AIROXR_TEST_MAIN(msgs) {
    round_trip<AllTypes>();
    round_trip<ActionRecord>();
    constants();
    bounds_are_enforced();
    decoder_enforces_bounds();
    return airoxr::test::finish("test_msgs");
}
