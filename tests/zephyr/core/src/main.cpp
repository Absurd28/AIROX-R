// SPDX-License-Identifier: Apache-2.0
// One ztest case per host test file. Each runner prints the CHECK that failed.
#include <zephyr/ztest.h>

#include "check.hpp"

int airoxr_run_result();
int airoxr_run_action();
int airoxr_run_variant();
int airoxr_run_cdr();
int airoxr_run_msgs();

#define AIROXR_ZTEST(name)                                                        \
    ZTEST(airoxr_core, test_##name) {                                             \
        airoxr::test::reset();                                                    \
        zassert_equal(airoxr_run_##name(), 0, "test_" #name ": see CHECK lines"); \
    }

AIROXR_ZTEST(result)
AIROXR_ZTEST(action)
AIROXR_ZTEST(variant)
AIROXR_ZTEST(cdr)
AIROXR_ZTEST(msgs)

ZTEST_SUITE(airoxr_core, NULL, NULL, NULL, NULL, NULL);
