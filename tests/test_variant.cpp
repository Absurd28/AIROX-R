// SPDX-License-Identifier: Apache-2.0
#include <cstring>

#include "airoxr/config.h"
#include "airoxr/variant.hpp"
#include "check.hpp"

// AIROXR_EXPECTED_VARIANT is set by tests/CMakeLists.txt from the defconfig in use,
// so this checks that the Kconfig choice reached the compiled code.
AIROXR_TEST_MAIN(variant) {
    CHECK_STREQ(airoxr::variant_name(), AIROXR_EXPECTED_VARIANT);

    const char* name = airoxr::variant_name();
    const bool expect_deterministic =
        std::strcmp(name, "nano") == 0 || std::strcmp(name, "space") == 0;
    CHECK(airoxr::deterministic() == expect_deterministic);

    // Variants with no person at a screen need an arm input for hazardous actions.
    const bool expect_arm = expect_deterministic || std::strcmp(name, "air") == 0;
#ifdef CONFIG_AIROXR_REQUIRE_PHYSICAL_ARM
    CHECK(expect_arm);
#else
    CHECK(!expect_arm);
#endif

    return airoxr::test::finish("test_variant");
}
