// SPDX-License-Identifier: Apache-2.0
// apps/update_agent's parts, apart from main() so the host tests can use them:
// a file slot for the Updater, the A/B boot state, and the test start.
//
// The agent is the Linux rover's bootloader, in the way MCUboot is the
// ESP32-S3's:
//
//   <state>/slot-a/base_controller    an image (an executable)
//   <state>/slot-b/base_controller    the other one
//   <state>/boot                      which is active, and what is pending
//
//  - A new image is written to the slot that is not active, read back and
//    hashed (the Updater), and made executable. Then it is pending.
//  - Pending -> a test start: the boot file says "testing" first, then the
//    image starts with AIROXR_UPDATE_CONFIRM set. It has a time limit to
//    confirm itself (image_confirm.hpp) after its self-test. Confirmed -> it
//    becomes the active slot and keeps running. It exits, or the time runs
//    out -> it is stopped and the active slot starts again (reverted).
//  - A test interrupted (the agent itself stopped) is reverted at the next
//    start, as MCUboot reverts an image that was never confirmed.
//  - The boot file is replaced atomically (write, fsync, rename).
#pragma once

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "updater.hpp"

namespace airoxr::update_agent {

/// The A/B state in <state>/boot. Slots are 'a' or 'b'; 0 means none.
struct BootState {
    char active = 'a';
    char pending = 0;  ///< written, verified, waiting for its test start
    char testing = 0;  ///< on its test start now (or interrupted during it)
};

constexpr char other_slot(char slot) noexcept {
    return slot == 'a' ? 'b' : 'a';
}

/// <state>/slot-<slot>/base_controller
std::string image_path(const std::string& state_dir, char slot);

/// Read <state>/boot. False if it is missing or not understood.
bool load_state(const std::string& state_dir, BootState& out);
/// Replace <state>/boot atomically. False if it could not be stored.
bool save_state(const std::string& state_dir, const BootState& state);

/// The Updater's slot: the inactive slot's image file.
class FileSlot final : public update::Slot {
  public:
    FileSlot(std::string state_dir, std::size_t capacity) noexcept
        : dir_(std::move(state_dir)), capacity_(capacity) {}
    ~FileSlot() { close_fd(); }
    FileSlot(const FileSlot&) = delete;
    FileSlot& operator=(const FileSlot&) = delete;

    [[nodiscard]] std::size_t capacity() const noexcept override { return capacity_; }
    bool open(std::size_t size) noexcept override;
    bool write(const std::uint8_t* data, std::size_t len) noexcept override;
    bool close() noexcept override;
    bool read(std::size_t offset, std::uint8_t* out, std::size_t len) noexcept override;
    bool request_test_boot() noexcept override;

    /// The slot being written ('a' or 'b'), once open() has run.
    [[nodiscard]] char target() const noexcept { return target_; }

  private:
    void close_fd() noexcept;

    std::string dir_;
    std::size_t capacity_;
    char target_ = 0;
    int fd_ = -1;
};

/// Start an image (exe) with AIROXR_UPDATE_CONFIRM=confirm_file if that is
/// not empty, in its own process group. Returns its pid, or -1.
pid_t spawn(const std::string& exe, const std::string& confirm_file);

/// The child has exited (reaped). status_out gets its wait status.
bool exited(pid_t pid, int* status_out = nullptr);

/// SIGTERM the child's group, then SIGKILL after grace_ms, and reap it.
void stop(pid_t pid, int grace_ms);

/// Run "exe --version" (at most timeout_ms) and return the version from its
/// "base_controller <version>" line, or "" if there is none.
std::string read_version(const std::string& exe, int timeout_ms);

enum class TestResult : std::uint8_t {
    kConfirmed,  ///< confirmed itself and is running (its pid is returned)
    kExited,     ///< exited before confirming
    kTimedOut,   ///< did not confirm within the limit: stopped
    kNoImage,    ///< could not be started
};
const char* to_string(TestResult result) noexcept;

/// Start exe for its test, and wait up to timeout_ms for it to confirm itself
/// by creating confirm_file (removed first). pid_out gets the running child
/// on kConfirmed, else -1.
TestResult test_start(const std::string& exe, const std::string& confirm_file, int timeout_ms,
                      pid_t& pid_out);

/// What try_pending did.
struct PendingOutcome {
    bool tested = false;  ///< there was something to test (or revert)
    TestResult result = TestResult::kNoImage;
    std::string version;   ///< the tested image's version ("" if unknown)
    const char* why = "";  ///< for a revert: no-version, exited, timed-out, interrupted, ...
    pid_t pid = -1;        ///< the confirmed image, running, on success
};

/// Do the boot step: a test interrupted earlier is reverted; a pending image
/// gets its test start. On success the state's active slot becomes the new
/// one. The state is saved at each step.
PendingOutcome try_pending(const std::string& state_dir, BootState& state, int timeout_ms);

}  // namespace airoxr::update_agent
