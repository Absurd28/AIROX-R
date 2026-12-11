// SPDX-License-Identifier: Apache-2.0
// One ztest case per host test file. Each runner prints the CHECK that failed.
#include <zephyr/ztest.h>

#include "check.hpp"

int airoxr_run_result();
int airoxr_run_action();
int airoxr_run_variant();
int airoxr_run_cdr();
int airoxr_run_msgs();
int airoxr_run_crypto();
int airoxr_run_token();
int airoxr_run_action_log();
int airoxr_run_broker();
int airoxr_run_pal();
int airoxr_run_watchdog();
int airoxr_run_ros2_keys();
int airoxr_run_node();
int airoxr_run_hal();
int airoxr_run_hal_sim();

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
AIROXR_ZTEST(crypto)
AIROXR_ZTEST(token)
AIROXR_ZTEST(action_log)
AIROXR_ZTEST(broker)
AIROXR_ZTEST(pal)
AIROXR_ZTEST(watchdog)
AIROXR_ZTEST(ros2_keys)
AIROXR_ZTEST(node)
AIROXR_ZTEST(hal)
AIROXR_ZTEST(hal_sim)

ZTEST_SUITE(airoxr_core, NULL, NULL, NULL, NULL, NULL);
