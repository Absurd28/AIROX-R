// SPDX-License-Identifier: Apache-2.0
// FileActionSink and scan_action_log (Linux): the chain survives a restart, a
// changed byte anywhere is found, an unfinished write is cut off, and a
// rotated file continues the chain.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/action_log_file.hpp"
#include "airoxr/msg_containers.hpp"
#include "check.hpp"

namespace {

using airoxr::ActionRecord;
using airoxr::FileActionSink;
using airoxr::FileLogError;
using airoxr::FileLogScan;
using airoxr::Sha256Digest;

std::array<char, 64> g_dir{};

void path_in_dir(std::array<char, 128>& out, const char* name) {
    (void)std::snprintf(out.data(), out.size(), "%s/%s", g_dir.data(), name);
}

ActionRecord record(const char* action, const char* reason) {
    ActionRecord r{};
    airoxr::msg_set(r.node, "base_controller");
    airoxr::msg_set(r.action, action);
    airoxr::msg_set(r.target, "base");
    r.action_class = ActionRecord::CLASS_ACTUATE;
    r.decision = ActionRecord::DECISION_DENY;
    airoxr::msg_set(r.reason, reason);
    return r;
}

FileLogScan scan(const char* path) {
    const auto s = airoxr::scan_action_log(path, Sha256Digest{}, 0, false, nullptr, nullptr);
    CHECK(s.has_value());
    return s.has_value() ? s.value() : FileLogScan{};
}

long file_size(const char* path) {
    struct stat st{};
    return (::stat(path, &st) == 0) ? static_cast<long>(st.st_size) : -1;
}

bool read_file(const char* path, std::array<std::uint8_t, 8192>& buf, std::size_t& n) {
    FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    n = std::fread(buf.data(), 1, buf.size(), f);
    (void)std::fclose(f);
    return true;
}

bool write_file(const char* path, const std::array<std::uint8_t, 8192>& buf, std::size_t n) {
    FILE* f = std::fopen(path, "wb");
    if (f == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(buf.data(), 1, n, f) == n;
    return std::fclose(f) == 0 && ok;
}

FileActionSink g_sink;

void test_restart_carries_the_chain() {
    std::array<char, 128> path{};
    path_in_dir(path, "restart.log");
    CHECK(g_sink.open(path.data(), 0).has_value());
    CHECK(g_sink.opened().records == 0);
    for (const char* a : {"base/drive", "base/arm", "base/drive"}) {
        const auto s = g_sink.append(record(a, "not-armed"));
        CHECK(s.has_value());
    }
    g_sink.close();

    const FileLogScan s1 = scan(path.data());
    CHECK(s1.records == 3 && !s1.broken && s1.torn_bytes == 0 && s1.next_sequence == 3);

    // A new process: open again and go on.
    CHECK(g_sink.open(path.data(), 0).has_value());
    CHECK(g_sink.opened().records == 3);
    CHECK(g_sink.next_sequence() == 3);
    const auto s = g_sink.append(record("base/drive", "allowed"));
    CHECK(s.has_value() && s.value() == 3);
    g_sink.close();
    const FileLogScan s2 = scan(path.data());
    CHECK(s2.records == 4 && !s2.broken && s2.last_hash != Sha256Digest{});
}

void test_every_changed_byte_is_found() {
    std::array<char, 128> path{};
    path_in_dir(path, "tamper.log");
    CHECK(g_sink.open(path.data(), 0).has_value());
    CHECK(g_sink.append(record("base/arm", "needs-token")).has_value());
    CHECK(g_sink.append(record("base/drive", "not-armed")).has_value());
    g_sink.close();

    std::array<std::uint8_t, 8192> original{};
    std::size_t n = 0;
    CHECK(read_file(path.data(), original, n));
    CHECK(n > 100);
    // Flip one bit at every offset in turn. The log may then look broken, or
    // (for the last frame's length) like an unfinished write that holds fewer
    // entries, but never like the intact log.
    int intact = 0;
    for (std::size_t i = 0; i < n; ++i) {
        std::array<std::uint8_t, 8192> copy = original;
        copy.at(i) ^= 0x01U;
        CHECK(write_file(path.data(), copy, n));
        const FileLogScan s = scan(path.data());
        if (!s.broken && s.torn_bytes == 0 && s.records == 2) {
            ++intact;
            std::fprintf(stderr, "byte %zu changed but not found\n", i);
        }
    }
    CHECK(intact == 0);

    // A changed entry in the middle: the sink refuses the file and leaves it.
    std::array<std::uint8_t, 8192> copy = original;
    copy.at(20) ^= 0x01U;
    CHECK(write_file(path.data(), copy, n));
    const auto opened = g_sink.open(path.data(), 0);
    CHECK(!opened.has_value() && opened.error() == FileLogError::kBroken);
    CHECK(file_size(path.data()) == static_cast<long>(n));
    CHECK(!g_sink.is_open());
}

void test_unfinished_write_is_cut_off() {
    std::array<char, 128> path{};
    path_in_dir(path, "torn.log");
    CHECK(g_sink.open(path.data(), 0).has_value());
    CHECK(g_sink.append(record("base/arm", "needs-token")).has_value());
    CHECK(g_sink.append(record("base/drive", "not-armed")).has_value());
    g_sink.close();
    const long whole = file_size(path.data());

    // Half a frame at the end, as a power cut mid-write would leave.
    FILE* f = std::fopen(path.data(), "ab");
    CHECK(f != nullptr);
    if (f != nullptr) {
        const std::array<std::uint8_t, 14> part = {200, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        CHECK(std::fwrite(part.data(), 1, part.size(), f) == part.size());
        (void)std::fclose(f);
    }
    const FileLogScan s = scan(path.data());
    CHECK(s.records == 2 && !s.broken && s.torn_bytes == 14);
    CHECK(static_cast<long>(s.valid_bytes) == whole);

    CHECK(g_sink.open(path.data(), 0).has_value());
    CHECK(file_size(path.data()) == whole);
    const auto seq = g_sink.append(record("base/drive", "not-armed"));
    CHECK(seq.has_value() && seq.value() == 2);
    g_sink.close();
    const FileLogScan s2 = scan(path.data());
    CHECK(s2.records == 3 && !s2.broken && s2.torn_bytes == 0);
}

void test_rotation_continues_the_chain() {
    std::array<char, 128> path{};
    std::array<char, 128> prev{};
    path_in_dir(path, "rotate.log");
    path_in_dir(prev, "rotate.log.1");
    CHECK(g_sink.open(path.data(), 600).has_value());
    for (int i = 0; i < 6; ++i) {
        CHECK(g_sink.append(record("base/drive", "not-armed")).has_value());
    }
    g_sink.close();
    CHECK(file_size(prev.data()) > 0);
    CHECK(file_size(path.data()) <= 600);

    // The rotated file read on its own, then the current one linked to it.
    const auto p = airoxr::scan_action_log(prev.data(), Sha256Digest{}, 0, true, nullptr, nullptr);
    CHECK(p.has_value() && !p.value().broken && p.value().records > 0);
    if (p.has_value()) {
        const FileLogScan& before = p.value();
        const auto c = airoxr::scan_action_log(path.data(), before.last_hash, before.next_sequence,
                                               false, nullptr, nullptr);
        CHECK(c.has_value() && !c.value().broken && c.value().records > 0);
        CHECK(c.has_value() && c.value().next_sequence == 6);
        // Not linked to the start of a log: the current file alone is broken.
        CHECK(scan(path.data()).broken);
    }
    // Reopening continues from both files.
    CHECK(g_sink.open(path.data(), 600).has_value());
    CHECK(g_sink.next_sequence() == 6);
    g_sink.close();
}

void test_errors() {
    std::array<char, 128> path{};
    path_in_dir(path, "bad-length.log");
    std::array<std::uint8_t, 8192> junk{};
    junk.at(0) = 0xFF;
    junk.at(1) = 0xFF;  // a frame of 65535 bytes: more than any entry
    CHECK(write_file(path.data(), junk, 64));
    CHECK(scan(path.data()).broken);

    path_in_dir(path, "missing.log");
    const FileLogScan empty = scan(path.data());
    CHECK(empty.records == 0 && !empty.broken);

    FileActionSink sink;
    const auto refused = sink.append(record("base/drive", "not-armed"));
    CHECK(!refused.has_value() && refused.error() == airoxr::LogError::kWriteFailed);
    std::array<char, 300> long_path{};
    long_path.fill('a');
    long_path.back() = '\0';
    const auto too_long = sink.open(long_path.data(), 0);
    CHECK(!too_long.has_value() && too_long.error() == FileLogError::kPathTooLong);
    CHECK_STREQ(airoxr::to_string(FileLogError::kBroken), "broken");
    CHECK_STREQ(airoxr::to_string(airoxr::LogError::kWriteFailed), "write-failed");
}

}  // namespace

AIROXR_TEST_MAIN(action_log_file) {
    (void)std::snprintf(g_dir.data(), g_dir.size(), "/tmp/airoxr-log-XXXXXX");
    if (::mkdtemp(g_dir.data()) == nullptr) {
        std::fprintf(stderr, "test_action_log_file: cannot make a temporary directory\n");
        return 1;
    }
    test_restart_carries_the_chain();
    test_every_changed_byte_is_found();
    test_unfinished_write_is_cut_off();
    test_rotation_continues_the_chain();
    test_errors();
    // Leave nothing behind.
    for (const char* name : {"restart.log", "tamper.log", "torn.log", "rotate.log", "rotate.log.1",
                             "bad-length.log"}) {
        std::array<char, 128> p{};
        path_in_dir(p, name);
        (void)::unlink(p.data());
    }
    (void)::rmdir(g_dir.data());
    return airoxr::test::finish("test_action_log_file");
}
