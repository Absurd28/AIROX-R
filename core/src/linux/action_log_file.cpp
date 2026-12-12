// SPDX-License-Identifier: Apache-2.0
// See airoxr/action_log_file.hpp.
#include "airoxr/action_log_file.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "airoxr/cdr.hpp"

namespace airoxr {

namespace {

// Bounded strings keep an ActionRecord's encoding under this size (as in
// action_log.cpp); a frame that claims more is broken.
constexpr std::size_t kRecordCdrMax = 512;
constexpr std::size_t kLengthSize = 4;
using Frame = std::array<std::uint8_t, kLengthSize + kRecordCdrMax>;

/// Read up to n bytes, retrying short reads. Returns the count read (less
/// than n only at the end of the file), or -1 on error.
ssize_t read_full(int fd, std::uint8_t* buf, std::size_t n) noexcept {
    std::size_t got = 0;
    while (got < n) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        const ssize_t r = ::read(fd, buf + got, n - got);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (r == 0) {
            break;
        }
        got += static_cast<std::size_t>(r);
    }
    return static_cast<ssize_t>(got);
}

bool write_full(int fd, const std::uint8_t* buf, std::size_t n) noexcept {
    std::size_t put = 0;
    while (put < n) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        const ssize_t w = ::write(fd, buf + put, n - put);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        put += static_cast<std::size_t>(w);
    }
    return true;
}

/// <path>.1 into out. False if it does not fit.
bool previous_path(const char* path, std::array<char, FileActionSink::kPathMax + 2>& out) noexcept {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    const int n = std::snprintf(out.data(), out.size(), "%s.1", path);
    return n > 0 && static_cast<std::size_t>(n) < out.size();
}

/// Sync the directory holding path, so a rename or a new file survives a
/// power cut. Best effort: some file systems do not support it.
void sync_parent(const char* path) noexcept {
    std::array<char, FileActionSink::kPathMax> dir{};
    const std::size_t len = std::strlen(path);
    if (len >= dir.size()) {
        return;
    }
    std::copy_n(path, len, dir.begin());
    std::size_t slash = len;
    for (std::size_t i = 0; i < len; ++i) {
        if (dir.at(i) == '/') {
            slash = i;
        }
    }
    if (slash == len) {
        dir.at(0) = '.';  // no directory part: the current directory
        dir.at(1) = '\0';
    } else {
        dir.at((slash == 0) ? 1 : slash) = '\0';  // keep "/" for the root
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    const int fd = ::open(dir.data(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        (void)::fsync(fd);
        (void)::close(fd);
    }
}

std::uint32_t load_le32(const Frame& frame) noexcept {
    return static_cast<std::uint32_t>(frame.at(0)) |
           (static_cast<std::uint32_t>(frame.at(1)) << 8U) |
           (static_cast<std::uint32_t>(frame.at(2)) << 16U) |
           (static_cast<std::uint32_t>(frame.at(3)) << 24U);
}

enum class FrameRead : std::uint8_t { kEntry, kEnd, kTorn, kBroken, kError };

/// Read the next frame's entry into entry; its length into len. kTorn sets
/// torn to the bytes of the unfinished frame.
// Two scratch frames, by role.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
FrameRead read_frame(int fd, Frame& frame, Frame& reencoded, ActionRecord& entry,
                     std::uint32_t& len, std::uint64_t& torn) noexcept {
    // NOLINTEND(bugprone-easily-swappable-parameters)
    const ssize_t h = read_full(fd, frame.data(), kLengthSize);
    if (h < 0) {
        return FrameRead::kError;
    }
    if (h == 0) {
        return FrameRead::kEnd;
    }
    if (static_cast<std::size_t>(h) < kLengthSize) {
        torn = static_cast<std::uint64_t>(h);
        return FrameRead::kTorn;
    }
    len = load_le32(frame);
    if (len == 0 || len > kRecordCdrMax) {
        return FrameRead::kBroken;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    std::uint8_t* const payload = frame.data() + kLengthSize;
    const ssize_t p = read_full(fd, payload, len);
    if (p < 0) {
        return FrameRead::kError;
    }
    if (static_cast<std::uint32_t>(p) < len) {
        torn = kLengthSize + static_cast<std::uint64_t>(p);
        return FrameRead::kTorn;
    }
    entry = ActionRecord{};
    if (!deserialize(payload, len, entry)) {
        return FrameRead::kBroken;
    }
    // Only the canonical encoding counts: a changed padding byte decodes to
    // the same entry but is still a change to the file.
    const auto again = serialize(entry, reencoded.data(), reencoded.size());
    if (!again || again.value() != len ||
        !std::equal(reencoded.begin(), std::next(reencoded.begin(), len), payload)) {
        return FrameRead::kBroken;
    }
    return FrameRead::kEntry;
}

}  // namespace

const char* to_string(FileLogError error) noexcept {
    switch (error) {
        case FileLogError::kPathTooLong:
            return "path-too-long";
        case FileLogError::kOpenFailed:
            return "open-failed";
        case FileLogError::kReadFailed:
            return "read-failed";
        case FileLogError::kBroken:
            return "broken";
        case FileLogError::kWriteFailed:
            return "write-failed";
    }
    return "unknown";
}

Result<FileLogScan, FileLogError> scan_action_log(const char* path, const Sha256Digest& prev_hash,
                                                  std::uint64_t first_sequence, bool unanchored,
                                                  FileLogVisitor visit, void* ctx) noexcept {
    FileLogScan scan;
    scan.first_sequence = first_sequence;
    scan.next_sequence = first_sequence;
    scan.last_hash = prev_hash;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            return scan;
        }
        return make_error(FileLogError::kOpenFailed);
    }
    // Static: an ActionRecord and two frames are too big for a small task
    // stack. scan and append never run at the same time (open() runs first).
    static Frame frame{};
    static Frame reencoded{};
    static ActionRecord entry{};
    bool read_error = false;
    while (true) {
        std::uint32_t len = 0;
        const FrameRead r = read_frame(fd, frame, reencoded, entry, len, scan.torn_bytes);
        if (r == FrameRead::kError) {
            read_error = true;
        }
        scan.broken = (r == FrameRead::kBroken);
        if (r != FrameRead::kEntry) {
            break;
        }
        if (unanchored && scan.records == 0) {
            scan.first_sequence = entry.sequence;
            scan.next_sequence = entry.sequence;
            scan.last_hash = entry.prev_hash;
        }
        const auto hash = action_record_hash(entry);
        if (entry.sequence != scan.next_sequence || entry.prev_hash != scan.last_hash || !hash ||
            hash.value() != entry.hash) {
            scan.broken = true;
            break;
        }
        if (visit != nullptr) {
            visit(entry, ctx);
        }
        ++scan.records;
        ++scan.next_sequence;
        scan.last_hash = entry.hash;
        scan.valid_bytes += kLengthSize + len;
    }
    (void)::close(fd);
    if (read_error) {
        return make_error(FileLogError::kReadFailed);
    }
    return scan;
}

FileActionSink::~FileActionSink() {
    close();
}

void FileActionSink::close() noexcept {
    if (fd_ >= 0) {
        (void)::close(fd_);
        fd_ = -1;
    }
}

Status<FileLogError> FileActionSink::open(const char* path, std::uint64_t max_bytes) noexcept {
    close();
    const std::size_t len = std::strlen(path);
    std::array<char, kPathMax + 2> prev_path{};
    if (len == 0 || len >= path_.size() || !previous_path(path, prev_path)) {
        return make_error(FileLogError::kPathTooLong);
    }
    // The chain starts at the rotated file's end, if there is one. That file
    // is read on its own (unanchored): its predecessor is gone.
    Sha256Digest start_hash{};
    std::uint64_t start_sequence = 0;
    struct stat st{};
    if (::stat(prev_path.data(), &st) == 0) {
        const auto prev = scan_action_log(prev_path.data(), start_hash, 0, true, nullptr, nullptr);
        if (!prev) {
            return make_error(prev.error());
        }
        if (prev.value().broken || prev.value().torn_bytes != 0) {
            return make_error(FileLogError::kBroken);
        }
        start_hash = prev.value().last_hash;
        start_sequence = prev.value().next_sequence;
    }
    const auto scan = scan_action_log(path, start_hash, start_sequence, false, nullptr, nullptr);
    if (!scan) {
        return make_error(scan.error());
    }
    opened_ = scan.value();
    if (opened_.broken) {
        return make_error(FileLogError::kBroken);
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    const int fd = ::open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
    if (fd < 0) {
        return make_error(FileLogError::kOpenFailed);
    }
    // A write that never finished (the process or the power stopped mid
    // frame) is cut off. append() had not returned for it, so nothing relied
    // on it.
    if (opened_.torn_bytes != 0 &&
        (::ftruncate(fd, static_cast<off_t>(opened_.valid_bytes)) != 0 || ::fsync(fd) != 0)) {
        (void)::close(fd);
        return make_error(FileLogError::kWriteFailed);
    }
    std::copy_n(path, len + 1, path_.begin());
    fd_ = fd;
    max_bytes_ = max_bytes;
    size_ = opened_.valid_bytes;
    next_sequence_ = opened_.next_sequence;
    last_hash_ = opened_.last_hash;
    sync_parent(path_.data());
    return Ok{};
}

bool FileActionSink::rotate() noexcept {
    std::array<char, kPathMax + 2> prev_path{};
    if (!previous_path(path_.data(), prev_path)) {
        return false;
    }
    close();
    if (::rename(path_.data(), prev_path.data()) != 0) {
        return false;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    fd_ = ::open(path_.data(), O_RDWR | O_CREAT | O_APPEND | O_TRUNC | O_CLOEXEC, 0640);
    if (fd_ < 0) {
        return false;
    }
    size_ = 0;
    sync_parent(path_.data());
    return true;
}

Result<std::uint64_t, LogError> FileActionSink::append(const ActionRecord& record) noexcept {
    if (fd_ < 0) {
        return make_error(LogError::kWriteFailed);
    }
    static ActionRecord entry{};
    static Frame frame{};
    entry = record;
    entry.sequence = next_sequence_;
    entry.prev_hash = last_hash_;
    const auto hash = action_record_hash(entry);
    if (!hash) {
        return make_error(hash.error());
    }
    entry.hash = hash.value();
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    const auto encoded = serialize(entry, frame.data() + kLengthSize, kRecordCdrMax);
    if (!encoded) {
        return make_error(LogError::kEncodeFailed);
    }
    const auto len = static_cast<std::uint32_t>(encoded.value());
    for (std::size_t i = 0; i < kLengthSize; ++i) {
        frame.at(i) = static_cast<std::uint8_t>((len >> (8U * i)) & 0xFFU);
    }
    const std::size_t total = kLengthSize + len;
    if (max_bytes_ != 0 && size_ != 0 && size_ + total > max_bytes_ && !rotate()) {
        return make_error(LogError::kWriteFailed);
    }
    if (!write_full(fd_, frame.data(), total) || ::fdatasync(fd_) != 0) {
        // Take back a partial frame, so the file stays a valid log. If that
        // fails too, the next open() finds a torn frame and cuts it off.
        if (::ftruncate(fd_, static_cast<off_t>(size_)) != 0) {
            return make_error(LogError::kWriteFailed);
        }
        return make_error(LogError::kWriteFailed);
    }
    size_ += total;
    last_hash_ = entry.hash;
    return next_sequence_++;
}

}  // namespace airoxr
