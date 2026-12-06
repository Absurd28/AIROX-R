// SPDX-License-Identifier: Apache-2.0
#include "airoxr/result.hpp"
#include "check.hpp"

namespace {

enum class ParseError { kEmpty, kNotADigit };

airoxr::Result<int, ParseError> parse_digit(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return airoxr::make_error(ParseError::kEmpty);
    }
    if (text[0] < '0' || text[0] > '9') {
        return airoxr::make_error(ParseError::kNotADigit);
    }
    return text[0] - '0';
}

airoxr::Status<ParseError> require_digit(const char* text) {
    const auto r = parse_digit(text);
    if (!r) {
        return airoxr::make_error(r.error());
    }
    return airoxr::Ok{};
}

}  // namespace

AIROXR_TEST_MAIN(result) {
    const auto seven = parse_digit("7");
    CHECK(seven.has_value());
    CHECK(static_cast<bool>(seven));
    CHECK(seven.value() == 7);
    CHECK(seven.value_if() != nullptr);
    CHECK(seven.error_if() == nullptr);
    CHECK(seven.value_or(-1) == 7);

    const auto empty = parse_digit("");
    CHECK(!empty.has_value());
    CHECK(empty.value_if() == nullptr);
    CHECK(empty.error() == ParseError::kEmpty);
    CHECK(empty.value_or(-1) == -1);

    const auto letter = parse_digit("x");
    CHECK(!letter);
    CHECK(letter.error() == ParseError::kNotADigit);

    CHECK(require_digit("3").has_value());
    const auto bad = require_digit(nullptr);
    CHECK(!bad.has_value());
    CHECK(bad.error() == ParseError::kEmpty);

    // Same type for value and error still works: the Err wrapper disambiguates.
    const airoxr::Result<int, int> as_value = 5;
    const airoxr::Result<int, int> as_error = airoxr::make_error(5);
    CHECK(as_value.has_value());
    CHECK(!as_error.has_value());
    CHECK(as_error.error() == 5);

    return airoxr::test::finish("test_result");
}
