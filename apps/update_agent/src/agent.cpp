// SPDX-License-Identifier: Apache-2.0
#include "agent.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/pal.hpp"

namespace airoxr::update_agent {

namespace {

constexpr std::int64_t kNsPerMs = 1'000'000;
constexpr int kPollMs = 20;

bool valid_slot(char c) noexcept {
    return c == 'a' || c == 'b';
}

std::string slot_dir(const std::string& state_dir, char slot) {
    return state_dir + "/slot-" + slot;
}

bool write_all(int fd, const char* data, std::size_t len) noexcept {
    while (len > 0) {
        const ssize_t n = ::write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        data += n;
        len -= static_cast<std::size_t>(n);
    }
    return true;
}

bool fsync_dir(const std::string& dir) noexcept {
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    return (::close(fd) == 0) && ok;
}

}  // namespace

std::string image_path(const std::string& state_dir, char slot) {
    return slot_dir(state_dir, slot) + "/base_controller";
}

bool load_state(const std::string& state_dir, BootState& out) {
    const std::string path = state_dir + "/boot";
    std::FILE* f = std::fopen(path.c_str(), "re");
    if (f == nullptr) {
        return false;
    }
    BootState s;
    s.active = 0;
    std::array<char, 64> line{};
    bool ok = true;
    while (std::fgets(line.data(), static_cast<int>(line.size()), f) != nullptr) {
        char value = 0;
        if (std::sscanf(line.data(), "active=%c", &value) == 1) {
            s.active = value;
        } else if (std::sscanf(line.data(), "pending=%c", &value) == 1) {
            s.pending = value == '-' ? 0 : value;
        } else if (std::sscanf(line.data(), "testing=%c", &value) == 1) {
            s.testing = value == '-' ? 0 : value;
        } else if (line.at(0) != '#' && line.at(0) != '\n') {
            ok = false;
        }
    }
    (void)std::fclose(f);
    if (!ok || !valid_slot(s.active) || (s.pending != 0 && !valid_slot(s.pending)) ||
        (s.testing != 0 && !valid_slot(s.testing))) {
        return false;
    }
    out = s;
    return true;
}

bool save_state(const std::string& state_dir, const BootState& state) {
    if (!valid_slot(state.active)) {
        return false;
    }
    std::array<char, 96> text{};
    const int n = std::snprintf(
        text.data(), text.size(),
        "# apps/update_agent boot state\nactive=%c\npending=%c\ntesting=%c\n", state.active,
        state.pending != 0 ? state.pending : '-', state.testing != 0 ? state.testing : '-');
    if (n <= 0 || static_cast<std::size_t>(n) >= text.size()) {
        return false;
    }
    const std::string tmp = state_dir + "/boot.tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    bool ok = write_all(fd, text.data(), static_cast<std::size_t>(n)) && ::fsync(fd) == 0;
    ok = (::close(fd) == 0) && ok;
    ok = ok && std::rename(tmp.c_str(), (state_dir + "/boot").c_str()) == 0;
    return ok && fsync_dir(state_dir);
}

// --- FileSlot ---------------------------------------------------------------

void FileSlot::close_fd() noexcept {
    if (fd_ >= 0) {
        (void)::close(fd_);
        fd_ = -1;
    }
}

bool FileSlot::open(std::size_t size) noexcept {
    close_fd();
    BootState state;
    if (!load_state(dir_, state) || size > capacity_) {
        return false;
    }
    target_ = other_slot(state.active);
    if (state.pending == target_) {
        state.pending = 0;  // an older image waiting there is replaced
        if (!save_state(dir_, state)) {
            return false;
        }
    }
    const std::string dir = slot_dir(dir_, target_);
    if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
        return false;
    }
    fd_ = ::open(image_path(dir_, target_).c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    return fd_ >= 0;
}

bool FileSlot::write(const std::uint8_t* data, std::size_t len) noexcept {
    return fd_ >= 0 && write_all(fd_, reinterpret_cast<const char*>(data), len);
}

bool FileSlot::close() noexcept {
    if (fd_ < 0) {
        return false;
    }
    const bool ok = ::fsync(fd_) == 0 && ::fchmod(fd_, 0755) == 0;
    close_fd();
    return ok && fsync_dir(slot_dir(dir_, target_));
}

bool FileSlot::read(std::size_t offset, std::uint8_t* out, std::size_t len) noexcept {
    // From the file on disk, not from what was written: a fresh descriptor.
    const int fd = ::open(image_path(dir_, target_).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    std::size_t done = 0;
    while (done < len) {
        const ssize_t n = ::pread(fd, out + done, len - done, static_cast<off_t>(offset + done));
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        done += static_cast<std::size_t>(n);
    }
    (void)::close(fd);
    return done == len;
}

bool FileSlot::request_test_boot() noexcept {
    BootState state;
    if (!valid_slot(target_) || !load_state(dir_, state) || state.active == target_) {
        return false;
    }
    state.pending = target_;
    return save_state(dir_, state);
}

// --- Processes ----------------------------------------------------------------

pid_t spawn(const std::string& exe, const std::string& confirm_file) {
    std::fflush(stdout);  // or the child would print what is buffered again
    const pid_t pid = ::fork();
    if (pid != 0) {
        return pid;  // the parent, or -1
    }
    (void)::setpgid(0, 0);
    if (confirm_file.empty()) {
        (void)::unsetenv("AIROXR_UPDATE_CONFIRM");
    } else {
        (void)::setenv("AIROXR_UPDATE_CONFIRM", confirm_file.c_str(), 1);
    }
    std::array<char*, 2> argv = {const_cast<char*>(exe.c_str()), nullptr};
    ::execv(exe.c_str(), argv.data());
    std::printf("update_agent: cannot start %s: %s\n", exe.c_str(), std::strerror(errno));
    std::fflush(stdout);
    ::_exit(127);
}

bool exited(pid_t pid, int* status_out) {
    if (pid <= 0) {
        return true;
    }
    int status = 0;
    const pid_t r = ::waitpid(pid, &status, WNOHANG);
    if (r == pid) {
        if (status_out != nullptr) {
            *status_out = status;
        }
        return true;
    }
    return r < 0 && errno == ECHILD;
}

void stop(pid_t pid, int grace_ms) {
    if (pid <= 0) {
        return;
    }
    (void)::kill(-pid, SIGTERM);
    (void)::kill(pid, SIGTERM);
    for (int waited = 0; waited < grace_ms; waited += kPollMs) {
        if (exited(pid)) {
            return;
        }
        pal::sleep_ns(kPollMs * kNsPerMs);
    }
    (void)::kill(-pid, SIGKILL);
    (void)::kill(pid, SIGKILL);
    int status = 0;
    (void)::waitpid(pid, &status, 0);
}

std::string read_version(const std::string& exe, int timeout_ms) {
    std::array<int, 2> fds{};
    if (::pipe2(fds.data(), O_CLOEXEC) != 0) {
        return "";
    }
    std::fflush(stdout);
    const pid_t pid = ::fork();
    if (pid < 0) {
        (void)::close(fds[0]);
        (void)::close(fds[1]);
        return "";
    }
    if (pid == 0) {
        (void)::setpgid(0, 0);
        (void)::dup2(fds[1], STDOUT_FILENO);
        std::array<char*, 3> argv = {const_cast<char*>(exe.c_str()), const_cast<char*>("--version"),
                                     nullptr};
        ::execv(exe.c_str(), argv.data());
        ::_exit(127);
    }
    (void)::close(fds[1]);
    std::string out;
    std::array<char, 256> buf{};
    const std::int64_t deadline = pal::monotonic_ns() + timeout_ms * kNsPerMs;
    for (;;) {
        const std::int64_t left_ms = (deadline - pal::monotonic_ns()) / kNsPerMs;
        if (left_ms <= 0 || out.size() > 1024) {
            break;
        }
        pollfd p{fds[0], POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(left_ms)) <= 0) {
            break;
        }
        const ssize_t n = ::read(fds[0], buf.data(), buf.size());
        if (n <= 0) {
            break;  // closed: the program has finished writing
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
    (void)::close(fds[0]);
    stop(pid, 200);
    static constexpr char kPrefix[] = "base_controller ";
    if (out.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0) {
        return "";
    }
    std::string version = out.substr(sizeof(kPrefix) - 1);
    const std::size_t end = version.find_first_of("\r\n \t");
    version = version.substr(0, end);
    if (version.empty() || version.size() > 32) {
        return "";
    }
    return version;
}

const char* to_string(TestResult result) noexcept {
    switch (result) {
        case TestResult::kConfirmed:
            return "confirmed";
        case TestResult::kExited:
            return "exited";
        case TestResult::kTimedOut:
            return "timed-out";
        case TestResult::kNoImage:
            return "no-image";
    }
    return "unknown";
}

TestResult test_start(const std::string& exe, const std::string& confirm_file, int timeout_ms,
                      pid_t& pid_out) {
    pid_out = -1;
    (void)::unlink(confirm_file.c_str());
    if (::access(exe.c_str(), X_OK) != 0) {
        return TestResult::kNoImage;
    }
    const pid_t pid = spawn(exe, confirm_file);
    if (pid < 0) {
        return TestResult::kNoImage;
    }
    const std::int64_t deadline = pal::monotonic_ns() + timeout_ms * kNsPerMs;
    while (pal::monotonic_ns() < deadline) {
        if (::access(confirm_file.c_str(), F_OK) == 0) {
            // Still running? An image that confirms and then dies is not good.
            pal::sleep_ns(kPollMs * kNsPerMs);
            if (exited(pid)) {
                return TestResult::kExited;
            }
            pid_out = pid;
            return TestResult::kConfirmed;
        }
        if (exited(pid)) {
            return TestResult::kExited;
        }
        pal::sleep_ns(kPollMs * kNsPerMs);
    }
    stop(pid, 1000);
    return TestResult::kTimedOut;
}

PendingOutcome try_pending(const std::string& state_dir, BootState& state, int timeout_ms) {
    PendingOutcome out;
    if (state.testing != 0) {
        // The agent stopped during a test: that image never confirmed.
        out.tested = true;
        out.why = "interrupted";
        state.testing = 0;
        (void)save_state(state_dir, state);
        if (state.pending == 0) {
            return out;
        }
    }
    if (state.pending == 0 || state.pending == state.active) {
        state.pending = 0;
        return out;
    }
    out.tested = true;
    const char slot = state.pending;
    state.testing = slot;
    state.pending = 0;
    if (!save_state(state_dir, state)) {
        out.why = "state-not-saved";
        state.testing = 0;
        return out;
    }
    const std::string exe = image_path(state_dir, slot);
    out.version = read_version(exe, 5000);
    if (out.version.empty()) {
        out.why = "no-version";
    } else {
        out.result = test_start(exe, state_dir + "/confirm", timeout_ms, out.pid);
        if (out.result != TestResult::kConfirmed) {
            out.why = to_string(out.result);
        }
    }
    if (out.result == TestResult::kConfirmed) {
        state.active = slot;
    }
    state.testing = 0;
    if (!save_state(state_dir, state) && out.result == TestResult::kConfirmed) {
        // Not recorded: treat it as not confirmed, as MCUboot would.
        stop(out.pid, 1000);
        out.pid = -1;
        out.result = TestResult::kExited;
        out.why = "state-not-saved";
        state.active = other_slot(slot);
    }
    return out;
}

}  // namespace airoxr::update_agent
