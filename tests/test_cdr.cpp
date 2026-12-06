// SPDX-License-Identifier: Apache-2.0
// CdrWriter, CdrReader and the fixed containers, byte by byte.
#include <cstdint>
#include <cstring>
#include <string>

#include "airoxr/cdr.hpp"
#include "airoxr/fixed.hpp"
#include "check.hpp"

using airoxr::CdrError;
using airoxr::CdrReader;
using airoxr::CdrWriter;

namespace {

bool bytes_equal(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) {
    return std::memcmp(a, b, n) == 0;
}

void header_and_alignment() {
    std::uint8_t buf[64] = {};
    CdrWriter w(buf, sizeof(buf));
    w.write(static_cast<std::uint8_t>(0x11));          // offset 0
    w.write(static_cast<std::uint32_t>(0x22334455U));  // padded to offset 4
    w.write(static_cast<std::int16_t>(-2));            // offset 8
    w.write(1.0);                                      // padded to offset 16
    w.write(true);                                     // offset 24
    const auto size = w.finish();
    CHECK(size.has_value());
    CHECK(size.value_or(0) == 4 + 25);

    const std::uint8_t expected[] = {
        0x00, 0x01, 0x00, 0x00,                          // header: CDR little-endian
        0x11, 0x00, 0x00, 0x00,                          // uint8 + 3 padding
        0x55, 0x44, 0x33, 0x22,                          // uint32
        0xFE, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // int16 + 6 padding
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,  // float64 1.0
        0x01,                                            // bool
    };
    CHECK(bytes_equal(buf, expected, sizeof(expected)));

    CdrReader r(buf, size.value_or(0));
    std::uint8_t u8 = 0;
    std::uint32_t u32 = 0;
    std::int16_t i16 = 0;
    double f64 = 0;
    bool flag = false;
    r.read(u8);
    r.read(u32);
    r.read(i16);
    r.read(f64);
    r.read(flag);
    CHECK(r.finish().has_value());
    CHECK(u8 == 0x11 && u32 == 0x22334455U && i16 == -2 && f64 == 1.0 && flag);
    CHECK(r.remaining() == 0);
}

void strings_and_counts() {
    std::uint8_t buf[64] = {};
    CdrWriter w(buf, sizeof(buf));
    w.write_string(std::string("hi"), 0);
    w.write_count(3, 0);
    for (std::uint8_t e = 1; e <= 3; ++e) {
        w.write(e);
    }
    const auto size = w.finish();
    CHECK(size.has_value());
    const std::uint8_t expected[] = {
        0x00, 0x01, 0x00, 0x00,  // header
        0x03, 0x00, 0x00, 0x00,  // length 3 including NUL
        'h',  'i',  0x00, 0x00,  // bytes, NUL, 1 padding before the count
        0x03, 0x00, 0x00, 0x00,  // count
        0x01, 0x02, 0x03,        // the three uint8 elements
    };
    CHECK(size.value_or(0) == sizeof(expected));
    CHECK(bytes_equal(buf, expected, sizeof(expected)));

    CdrReader r(buf, size.value_or(0));
    airoxr::FixedString<4> s;
    std::size_t count = 0;
    r.read_string(s, 0);
    r.read_count(count, 0);
    CHECK(r.ok());
    CHECK(s == "hi");
    CHECK(count == 3);
    CHECK(r.remaining() == 3);

    // A count with fewer bytes left than elements is treated as corrupt.
    CdrReader short_input(buf, size.value_or(0) - 1);
    short_input.read_string(s, 0);
    short_input.read_count(count, 0);
    CHECK(short_input.finish().error() == CdrError::kTruncated);
}

void writer_errors() {
    std::uint8_t tiny[3] = {};
    CdrWriter no_room_for_header(tiny, sizeof(tiny));
    CHECK(!no_room_for_header.finish().has_value());

    std::uint8_t buf[7] = {};
    CdrWriter w(buf, sizeof(buf));
    w.write(static_cast<std::uint32_t>(1));  // needs 8 bytes in all
    const auto full = w.finish();
    CHECK(!full.has_value());
    CHECK(full.error() == CdrError::kBufferFull);

    std::uint8_t big[64] = {};
    CdrWriter bounded(big, sizeof(big));
    bounded.write_string(std::string("toolong"), 3);
    CHECK(bounded.finish().error() == CdrError::kBoundExceeded);

    CdrWriter seq(big, sizeof(big));
    seq.write_count(5, 4);
    CHECK(seq.finish().error() == CdrError::kBoundExceeded);

    // The first error sticks; later writes do nothing.
    CdrWriter sticky(buf, sizeof(buf));
    sticky.write(static_cast<std::uint64_t>(1));
    sticky.write(static_cast<std::uint8_t>(1));
    CHECK(sticky.finish().error() == CdrError::kBufferFull);
}

void reader_errors() {
    const std::uint8_t short_input[] = {0x00, 0x01};
    CHECK(CdrReader(short_input, sizeof(short_input)).finish().error() == CdrError::kTruncated);

    const std::uint8_t big_endian[] = {0x00, 0x00, 0x00, 0x00, 1, 0, 0, 0};
    CHECK(CdrReader(big_endian, sizeof(big_endian)).finish().error() == CdrError::kBadHeader);

    const std::uint8_t three_bytes[] = {0x00, 0x01, 0x00, 0x00, 1, 2, 3};
    CdrReader r1(three_bytes, sizeof(three_bytes));
    std::uint32_t v = 77;
    r1.read(v);
    CHECK(r1.finish().error() == CdrError::kTruncated);
    CHECK(v == 77);  // unchanged on error

    const std::uint8_t zero_length[] = {0x00, 0x01, 0x00, 0x00, 0, 0, 0, 0};
    CdrReader r2(zero_length, sizeof(zero_length));
    airoxr::FixedString<8> s;
    r2.read_string(s, 0);
    CHECK(r2.finish().error() == CdrError::kBadString);

    const std::uint8_t no_nul[] = {0x00, 0x01, 0x00, 0x00, 2, 0, 0, 0, 'a', 'b'};
    CdrReader r3(no_nul, sizeof(no_nul));
    r3.read_string(s, 0);
    CHECK(r3.finish().error() == CdrError::kBadString);

    const std::uint8_t too_long[] = {0x00, 0x01, 0x00, 0x00, 4, 0, 0, 0, 'a', 'b', 'c', 0};
    CdrReader r4(too_long, sizeof(too_long));
    airoxr::FixedString<2> small;
    r4.read_string(small, 0);  // fits no bound, but not the capacity
    CHECK(r4.finish().error() == CdrError::kBoundExceeded);
    CdrReader r5(too_long, sizeof(too_long));
    r5.read_string(s, 2);  // exceeds the .msg bound
    CHECK(r5.finish().error() == CdrError::kBoundExceeded);

    // A corrupt count larger than the input must fail, not allocate.
    const std::uint8_t huge_count[] = {0x00, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x7F, 1};
    CdrReader r6(huge_count, sizeof(huge_count));
    std::size_t count = 0;
    r6.read_count(count, 0);
    CHECK(r6.finish().error() == CdrError::kTruncated);
    CHECK(count == 0);
}

void fixed_containers() {
    airoxr::FixedString<3> s;
    CHECK(s.assign("abc"));
    CHECK(!s.assign("abcd"));
    CHECK(s == "abc");  // unchanged after a failed assign
    CHECK(s.size() == 3 && std::strlen(s.c_str()) == 3);

    airoxr::FixedVector<int, 2> v;
    CHECK(v.push_back(1) && v.push_back(2));
    CHECK(!v.push_back(3));
    CHECK(v.size() == 2 && v[1] == 2);
    CHECK(!v.resize(3));
    CHECK(v.resize(1) && v.size() == 1);
    CHECK(v.resize(2) && v[1] == 0);  // regrown slots are reset
}

void error_names() {
    CHECK_STREQ(airoxr::to_string(CdrError::kBoundExceeded), "bound-exceeded");
    CHECK_STREQ(airoxr::to_string(CdrError::kTruncated), "truncated");
}

}  // namespace

AIROXR_TEST_MAIN(cdr) {
    header_and_alignment();
    strings_and_counts();
    writer_errors();
    reader_errors();
    fixed_containers();
    error_names();
    return airoxr::test::finish("test_cdr");
}
