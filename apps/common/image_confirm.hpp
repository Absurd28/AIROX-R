// SPDX-License-Identifier: Apache-2.0
// The running image's place in an update: is it being tested, and confirming
// it once its self-test has passed. One call for both kinds of robot:
//
//  - Zephyr under MCUboot: MCUboot's image state. An unconfirmed image is
//    being test-booted; confirming writes MCUboot's image-ok flag.
//  - Linux under apps/update_agent: the agent starts a new image for its test
//    with AIROXR_UPDATE_CONFIRM set to a file path; confirming creates that
//    file. Without the variable the image is not being tested.
//  - Anything else is never being tested, and confirming does nothing.
#pragma once

namespace airoxr::apps {

/// The running image is on a test start and must confirm itself, or be reverted.
bool image_is_test() noexcept;

/// Confirm the running image. False if that could not be recorded.
bool image_confirm() noexcept;

}  // namespace airoxr::apps
