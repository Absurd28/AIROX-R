// SPDX-License-Identifier: Apache-2.0
// Updater: receives a firmware image over the bus into the update slot, checks
// it, and asks the bootloader to test it. Portable: the Zephyr apps
// (apps/update_node, the ESP32-S3 rover's base_controller) give it MCUboot's
// secondary slot; apps/update_agent on Linux gives it a file slot, and plays
// the bootloader itself; the host unit tests a fake one.
//
//   /update/begin   airoxr_msgs/UpdateBegin   in   start; the hazardous action
//                                                  update/install, target = the
//                                                  image's SHA-256 in hex
//   /update/chunk   airoxr_msgs/UpdateChunk   in   the image, in order
//   /update/status  airoxr_msgs/UpdateStatus  out  after each request, and on demand
//
// Safety and grounding:
//  - Installing goes to the permission broker as a hazardous action: refused
//    (and logged) without a signed confirmation naming exactly this image's
//    SHA-256, and, where Core requires it, without the arm input.
//  - Nothing is written before the broker allows it.
//  - After the last chunk the image is read back from flash and hashed; a
//    mismatch is a failure (logged), and no test boot is requested.
//  - The bootloader is asked for a *test* boot only: the new image must
//    confirm itself (apps/update_node's self-test), or the bootloader puts
//    the previous image back at the next restart.
//
// Threads: the subscriptions only queue a request; poll() does the work, from
// the caller's thread, so a slow flash erase never runs in the transport's.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "airoxr/action_log.hpp"
#include "airoxr/crypto.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr_msgs/msg/update_begin.hpp"
#include "airoxr_msgs/msg/update_chunk.hpp"
#include "airoxr_msgs/msg/update_status.hpp"

namespace airoxr::update {

/// Where an incoming image is written (MCUboot's secondary slot on Zephyr).
class Slot {
  public:
    /// The largest image that fits.
    [[nodiscard]] virtual std::size_t capacity() const noexcept = 0;
    /// Prepare to write size bytes from offset 0 (erasing as needed).
    virtual bool open(std::size_t size) noexcept = 0;
    /// Append the next len bytes.
    virtual bool write(const std::uint8_t* data, std::size_t len) noexcept = 0;
    /// Flush what is buffered.
    virtual bool close() noexcept = 0;
    /// Read back len bytes at offset, from the storage itself.
    virtual bool read(std::size_t offset, std::uint8_t* out, std::size_t len) noexcept = 0;
    /// Ask the bootloader to boot the slot's image once, as a test.
    virtual bool request_test_boot() noexcept = 0;

  protected:
    Slot() = default;
    ~Slot() = default;
    Slot(const Slot&) = default;
    Slot& operator=(const Slot&) = default;
};

/// Whether the physical arm input is active now.
using ArmInputFn = bool (*)(void* ctx) noexcept;

struct Config {
    const char* version = "";
    bool confirmed = false;          ///< the running image is confirmed (reported only)
    ArmInputFn arm_input = nullptr;  ///< nullptr: no arm input (never active)
    void* arm_ctx = nullptr;
};

enum class State : std::uint8_t {
    kIdle,
    kReceiving,
    kRebooting,  ///< written, verified, test boot requested: the caller restarts
    kRefused,    ///< the broker refused the install
    kFailed,     ///< writing or verifying failed
};

const char* to_string(State state) noexcept;

class Updater {
  public:
    /// node, slot and log must outlive this object.
    Updater(Node& node, Slot& slot, ActionSink& log, const Config& config) noexcept;

    /// Subscribe and advertise. False if a topic could not be set up.
    bool start() noexcept;

    /// Handle the queued request, if any, then publish /update/status if it
    /// changed or force is set. Call often (every few ms while receiving).
    void poll(bool force = false) noexcept;

    /// The running image was confirmed with the bootloader (call from poll()'s thread).
    void set_confirmed(bool confirmed) noexcept {
        config_.confirmed = confirmed;
        changed_ = true;
    }

    /// Start over as a freshly booted node would (apps/update_agent, after a
    /// test start, has no restart to do it): idle, nothing received, and the
    /// running image's version (which must outlive this object) and state.
    void reset(const char* version, bool confirmed) noexcept {
        {
            const pal::LockGuard lock(mutex_);
            pending_begin_.reset();
            pending_chunk_.reset();
        }
        state_ = State::kIdle;
        size_ = 0;
        received_ = 0;
        detail_ = "";
        config_.version = version;
        config_.confirmed = confirmed;
        changed_ = true;
    }

    /// The image is in place and a test boot is requested: restart now.
    [[nodiscard]] bool reboot_requested() const noexcept { return state_ == State::kRebooting; }
    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] std::uint32_t received() const noexcept { return received_; }
    /// The status poll() last published (for tests).
    [[nodiscard]] const airoxr_msgs::msg::UpdateStatus& last_status() const noexcept {
        return status_;
    }

  private:
    static void on_begin(const airoxr_msgs::msg::UpdateBegin& msg, void* self) noexcept;
    static void on_chunk(const airoxr_msgs::msg::UpdateChunk& msg, void* self) noexcept;
    void handle_begin(const airoxr_msgs::msg::UpdateBegin& msg) noexcept;
    void handle_chunk(const airoxr_msgs::msg::UpdateChunk& msg) noexcept;
    void finish() noexcept;
    void fail(const char* detail) noexcept;
    void log_event(const char* action, const char* reason) noexcept;

    Node& node_;
    Slot& slot_;
    ActionSink& log_;
    Config config_;
    std::optional<Publisher<airoxr_msgs::msg::UpdateStatus>> pub_;

    // One queued request, from the transport's thread to poll().
    mutable pal::Mutex mutex_;
    std::optional<airoxr_msgs::msg::UpdateBegin> pending_begin_;
    std::optional<airoxr_msgs::msg::UpdateChunk> pending_chunk_;

    State state_ = State::kIdle;
    std::uint32_t size_ = 0;
    std::uint32_t received_ = 0;
    Sha256Digest expected_{};
    std::array<char, 2 * kSha256Size + 1> target_{};  // the SHA-256 in hex
    const char* detail_ = "";
    bool changed_ = true;
    airoxr_msgs::msg::UpdateStatus status_{};
};

}  // namespace airoxr::update
