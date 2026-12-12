// SPDX-License-Identifier: Apache-2.0
// The action log on disk (Linux). FileActionSink appends every entry the
// broker logs to a file, hash-chained exactly as ActionLog chains them, and
// the entry is on disk (fdatasync) before append() returns. A process that
// restarts reads the file, checks it, and carries the chain on. A file that
// fails the check is left as it is and not appended to.
//
// File format: frames, each a 4-byte little-endian length followed by that
// many bytes of the entry's CDR encoding (hash filled in). When a file would
// grow past max_bytes it becomes <path>.1 (replacing an older one) and a new
// file continues the chain. scan_action_log() reads either file; the
// airoxr-log tool (apps/airoxr_log) prints and verifies them.
//
// A hash chain shows that entries were changed or removed in the middle. It
// cannot show that the newest entries were cut off the end; that needs a copy
// of the last hash kept somewhere else.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/action_log.hpp"
#include "airoxr/crypto.hpp"
#include "airoxr/result.hpp"

namespace airoxr {

enum class FileLogError : std::uint8_t {
    kPathTooLong,  ///< The path does not fit FileActionSink's buffer.
    kOpenFailed,   ///< The file cannot be opened or created.
    kReadFailed,   ///< Reading it failed.
    kBroken,       ///< An entry fails the check (see FileLogScan).
    kWriteFailed,  ///< Truncating an unfinished write failed.
};

const char* to_string(FileLogError error) noexcept;

/// What scan_action_log() found in one file.
struct FileLogScan {
    std::uint64_t records = 0;         ///< entries that passed the check
    bool broken = false;               ///< an entry failed the check
    std::uint64_t valid_bytes = 0;     ///< bytes before the first bad or unfinished frame
    std::uint64_t torn_bytes = 0;      ///< trailing bytes of an unfinished write
    std::uint64_t first_sequence = 0;  ///< sequence of the file's first entry
    std::uint64_t next_sequence = 0;   ///< sequence the next entry gets
    Sha256Digest last_hash{};          ///< hash of the last good entry (or the start link)
};

/// Called for each entry that passes the check, in order.
using FileLogVisitor = void (*)(const ActionRecord& record, void* ctx);

/// Read and check the log file at path. The chain must start at prev_hash
/// and first_sequence (zeros and 0 for a log's first file, or the previous
/// file's last hash and next sequence). With unanchored, the first entry's
/// own prev_hash and sequence are taken as the start: for a file whose
/// predecessor is gone. A missing file is an empty log. Each entry must
/// decode, re-encode to the same bytes, link to the one before, have the
/// next sequence number and its own correct hash; the first that does not
/// sets broken. A frame cut short at the end of the file is an unfinished
/// write (torn_bytes), not a broken entry.
Result<FileLogScan, FileLogError> scan_action_log(const char* path, const Sha256Digest& prev_hash,
                                                  std::uint64_t first_sequence, bool unanchored,
                                                  FileLogVisitor visit, void* ctx) noexcept;

class FileActionSink final : public ActionSink {
  public:
    static constexpr std::size_t kPathMax = 256;

    FileActionSink() = default;
    ~FileActionSink();
    FileActionSink(const FileActionSink&) = delete;
    FileActionSink& operator=(const FileActionSink&) = delete;
    FileActionSink(FileActionSink&&) = delete;
    FileActionSink& operator=(FileActionSink&&) = delete;

    /// Open or create the log at path and check it, with <path>.1 before it
    /// if there is one. An unfinished write at the end is cut off. kBroken if
    /// either file fails the check; the files are not changed. max_bytes = 0
    /// means the file is never rotated.
    Status<FileLogError> open(const char* path, std::uint64_t max_bytes) noexcept;
    void close() noexcept;

    /// Append, chain and write through. kWriteFailed if it is not on disk.
    Result<std::uint64_t, LogError> append(const ActionRecord& record) noexcept override;

    /// What open() found in the current file.
    [[nodiscard]] const FileLogScan& opened() const noexcept { return opened_; }
    [[nodiscard]] std::uint64_t next_sequence() const noexcept { return next_sequence_; }
    [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }

  private:
    bool rotate() noexcept;

    int fd_ = -1;
    std::array<char, kPathMax> path_{};
    std::uint64_t max_bytes_ = 0;
    std::uint64_t size_ = 0;
    std::uint64_t next_sequence_ = 0;
    Sha256Digest last_hash_{};
    FileLogScan opened_{};
};

}  // namespace airoxr
