// SPDX-License-Identifier: Apache-2.0
// apps/update_agent's parts, with small shell scripts standing in for
// base_controller images: the boot file, the file slot (writes the inactive
// slot, reads back from disk, marks it pending), the version query, and the
// test start (confirmed, exited, timed out, interrupted) with its revert.
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "agent.hpp"
#include "check.hpp"

using namespace airoxr::update_agent;

namespace {

std::string make_dir() {
    std::array<char, 64> tmpl{};
    (void)std::snprintf(tmpl.data(), tmpl.size(), "/tmp/airoxr-agent-XXXXXX");
    const char* d = ::mkdtemp(tmpl.data());
    CHECK(d != nullptr);
    return d != nullptr ? std::string(d) : std::string("/tmp");
}

void remove_tree(const std::string& dir) {
    const std::string cmd = "rm -rf '" + dir + "'";
    CHECK(std::system(cmd.c_str()) == 0);
}

/// A script image: prints its version for --version, otherwise runs body.
std::vector<std::uint8_t> script(const char* version, const char* body) {
    std::string s = "#!/bin/sh\nif [ \"$1\" = --version ]; then echo \"base_controller ";
    s += version;
    s += "\"; exit 0; fi\n";
    s += body;
    s += "\n";
    return {s.begin(), s.end()};
}

/// Confirms (as base_controller does after its self-test), then keeps running.
const char* const kGood =
    "[ -n \"$AIROXR_UPDATE_CONFIRM\" ] && echo confirmed > \"$AIROXR_UPDATE_CONFIRM\"\nexec sleep "
    "30";
const char* const kFails = "echo 'self-test failed'; exit 1";
const char* const kHangs = "exec sleep 30";

/// Write an image through the slot, as the Updater does. Returns the slot used.
char install(const std::string& dir, const std::vector<std::uint8_t>& image, bool test_boot) {
    FileSlot slot(dir, 1U << 20U);
    CHECK(slot.open(image.size()));
    CHECK(slot.write(image.data(), image.size() / 2));
    CHECK(slot.write(image.data() + image.size() / 2, image.size() - image.size() / 2));
    CHECK(slot.close());
    std::vector<std::uint8_t> back(image.size());
    CHECK(slot.read(0, back.data(), back.size()));
    CHECK(back == image);
    if (test_boot) {
        CHECK(slot.request_test_boot());
    }
    return slot.target();
}

/// A state dir whose slot a holds image (active).
std::string rig(const std::vector<std::uint8_t>& image) {
    const std::string dir = make_dir();
    CHECK(::mkdir((dir + "/slot-a").c_str(), 0755) == 0);
    std::FILE* f = std::fopen(image_path(dir, 'a').c_str(), "wb");
    CHECK(f != nullptr);
    if (f != nullptr) {
        CHECK(std::fwrite(image.data(), 1, image.size(), f) == image.size());
        CHECK(std::fclose(f) == 0);
    }
    CHECK(::chmod(image_path(dir, 'a').c_str(), 0755) == 0);
    CHECK(save_state(dir, BootState{}));
    return dir;
}

void test_boot_file() {
    const std::string dir = make_dir();
    BootState s;
    CHECK(!load_state(dir, s));  // none yet
    s.active = 'b';
    s.pending = 'a';
    CHECK(save_state(dir, s));
    BootState back;
    CHECK(load_state(dir, back));
    CHECK(back.active == 'b' && back.pending == 'a' && back.testing == 0);
    // Not understood: refused, not guessed.
    std::FILE* f = std::fopen((dir + "/boot").c_str(), "w");
    CHECK(f != nullptr);
    if (f != nullptr) {
        (void)std::fputs("active=z\n", f);
        (void)std::fclose(f);
    }
    CHECK(!load_state(dir, back));
    BootState bad;
    bad.active = 'q';
    CHECK(!save_state(dir, bad));
    remove_tree(dir);
}

void test_slot_writes_the_inactive_slot() {
    const std::string dir = rig(script("1.0.0", kGood));
    const auto image = script("2.0.0", kGood);
    CHECK(install(dir, image, false) == 'b');
    struct stat st{};
    CHECK(::stat(image_path(dir, 'b').c_str(), &st) == 0 && (st.st_mode & S_IXUSR) != 0);
    BootState s;
    CHECK(load_state(dir, s) && s.active == 'a' && s.pending == 0);
    // A test boot is only asked for after the write.
    FileSlot slot(dir, 1U << 20U);
    CHECK(!slot.request_test_boot());  // nothing opened
    CHECK(install(dir, image, true) == 'b');
    CHECK(load_state(dir, s) && s.active == 'a' && s.pending == 'b');
    // Too big for the slot: refused before anything is written.
    FileSlot small(dir, 16);
    CHECK(!small.open(17));
    remove_tree(dir);
}

void test_read_version() {
    const std::string dir = rig(script("1.4.2", kGood));
    CHECK(read_version(image_path(dir, 'a'), 3000) == "1.4.2");
    // Not a base_controller: no version, not a guess.
    const std::string other = dir + "/other";
    std::FILE* f = std::fopen(other.c_str(), "w");
    CHECK(f != nullptr);
    if (f != nullptr) {
        (void)std::fputs("#!/bin/sh\necho hello\n", f);
        (void)std::fclose(f);
    }
    CHECK(::chmod(other.c_str(), 0755) == 0);
    CHECK(read_version(other, 3000).empty());
    CHECK(read_version(dir + "/missing", 3000).empty());
    remove_tree(dir);
}

void test_good_image_becomes_active() {
    const std::string dir = rig(script("1.0.0", kGood));
    (void)install(dir, script("2.0.0", kGood), true);
    BootState s;
    CHECK(load_state(dir, s));
    const PendingOutcome o = try_pending(dir, s, 5000);
    CHECK(o.tested);
    CHECK(o.result == TestResult::kConfirmed);
    CHECK(o.version == "2.0.0");
    CHECK(o.pid > 0);
    CHECK(s.active == 'b' && s.pending == 0 && s.testing == 0);
    BootState saved;
    CHECK(load_state(dir, saved) && saved.active == 'b' && saved.pending == 0);
    CHECK(!exited(o.pid));  // still running
    stop(o.pid, 1000);
    CHECK(exited(o.pid));
    // The next update goes to the slot that is not active now.
    CHECK(install(dir, script("3.0.0", kGood), false) == 'a');
    remove_tree(dir);
}

void test_failing_image_is_reverted() {
    const std::string dir = rig(script("1.0.0", kGood));
    (void)install(dir, script("3.0.0", kFails), true);
    BootState s;
    CHECK(load_state(dir, s));
    const PendingOutcome o = try_pending(dir, s, 5000);
    CHECK(o.tested && o.result == TestResult::kExited);
    CHECK(std::strcmp(o.why, "exited") == 0);
    CHECK(o.pid == -1);
    CHECK(s.active == 'a' && s.pending == 0 && s.testing == 0);
    BootState saved;
    CHECK(load_state(dir, saved) && saved.active == 'a' && saved.testing == 0);
    remove_tree(dir);
}

void test_silent_image_times_out() {
    const std::string dir = rig(script("1.0.0", kGood));
    (void)install(dir, script("4.0.0", kHangs), true);
    BootState s;
    CHECK(load_state(dir, s));
    const PendingOutcome o = try_pending(dir, s, 600);
    CHECK(o.tested && o.result == TestResult::kTimedOut);
    CHECK(std::strcmp(o.why, "timed-out") == 0);
    CHECK(s.active == 'a');
    remove_tree(dir);
}

void test_image_without_version_is_not_started() {
    const std::string dir = rig(script("1.0.0", kGood));
    const std::string text = "#!/bin/sh\nexit 0\n";
    (void)install(dir, std::vector<std::uint8_t>(text.begin(), text.end()), true);
    BootState s;
    CHECK(load_state(dir, s));
    const PendingOutcome o = try_pending(dir, s, 2000);
    CHECK(o.tested && std::strcmp(o.why, "no-version") == 0);
    CHECK(s.active == 'a');
    remove_tree(dir);
}

void test_interrupted_test_is_reverted() {
    const std::string dir = rig(script("1.0.0", kGood));
    (void)install(dir, script("2.0.0", kGood), false);
    BootState s;
    s.testing = 'b';  // the agent stopped during b's test start
    CHECK(save_state(dir, s));
    BootState loaded;
    CHECK(load_state(dir, loaded));
    const PendingOutcome o = try_pending(dir, loaded, 2000);
    CHECK(o.tested && std::strcmp(o.why, "interrupted") == 0);
    CHECK(loaded.active == 'a' && loaded.testing == 0);
    BootState saved;
    CHECK(load_state(dir, saved) && saved.active == 'a' && saved.testing == 0);
    remove_tree(dir);
}

void test_nothing_pending() {
    const std::string dir = rig(script("1.0.0", kGood));
    BootState s;
    CHECK(load_state(dir, s));
    const PendingOutcome o = try_pending(dir, s, 1000);
    CHECK(!o.tested && o.pid == -1 && s.active == 'a');
    remove_tree(dir);
}

}  // namespace

AIROXR_TEST_MAIN(update_agent) {
    (void)::signal(SIGPIPE, SIG_IGN);
    test_boot_file();
    test_slot_writes_the_inactive_slot();
    test_read_version();
    test_good_image_becomes_active();
    test_failing_image_is_reverted();
    test_silent_image_times_out();
    test_image_without_version_is_not_started();
    test_interrupted_test_is_reverted();
    test_nothing_pending();
    return airoxr::test::finish("test_update_agent");
}
