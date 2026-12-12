// SPDX-License-Identifier: Apache-2.0
// airoxr-log: print or verify the action log that FileActionSink writes
// (airoxr/action_log_file.hpp).
//
//   airoxr-log verify FILE [FILE...]
//   airoxr-log show FILE [FILE...]
//
// Give the files oldest first (actions.log.1 actions.log): each must continue
// the chain where the one before it ends. The first file is checked from its
// own first entry if that is not the start of the log (the files before it
// were rotated away). Exit status: 0 intact, 1 an entry fails the check,
// 2 a file cannot be read or the arguments are wrong.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "airoxr/action_log_file.hpp"

namespace {

using airoxr::ActionRecord;

void print_entry(const ActionRecord& r, void* /*ctx*/) {
    static constexpr std::array<const char*, 3> kDecisions = {"allow", "confirm", "deny"};
    static constexpr std::array<const char*, 3> kOrigins = {"local", "operator", "assistant"};
    const char* d = r.decision < kDecisions.size() ? kDecisions.at(r.decision) : "?";
    const char* o = r.origin < kOrigins.size() ? kOrigins.at(r.origin) : "?";
    const std::time_t sec = r.stamp.sec;
    std::tm tm{};
    std::array<char, 32> when{};
    if (gmtime_r(&sec, &tm) == nullptr ||
        std::strftime(when.data(), when.size(), "%Y-%m-%dT%H:%M:%S", &tm) == 0) {
        std::snprintf(when.data(), when.size(), "?");
    }
    std::printf(
        "%llu %s.%03uZ %s %.*s %.*s %.*s %.*s %s\n", static_cast<unsigned long long>(r.sequence),
        when.data(), static_cast<unsigned>(r.stamp.nanosec / 1000000U), d,
        static_cast<int>(r.action.size()), r.action.data(), static_cast<int>(r.target.size()),
        r.target.data(), static_cast<int>(r.reason.size()), r.reason.data(),
        static_cast<int>(r.node.size()), r.node.data(), o);
}

int usage() {
    std::fprintf(stderr, "usage: airoxr-log verify|show FILE [FILE...]  (oldest first)\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        return usage();
    }
    const bool show = std::strcmp(argv[1], "show") == 0;
    if (!show && std::strcmp(argv[1], "verify") != 0) {
        return usage();
    }
    airoxr::Sha256Digest prev{};
    std::uint64_t next = 0;
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const char* path = argv[i];
        // The first file: from the log's start if it is one, else from its
        // own first entry.
        bool unanchored = false;
        if (i == 2) {
            const auto probe = airoxr::scan_action_log(path, prev, 0, false, nullptr, nullptr);
            unanchored = probe.has_value() && probe.value().broken && probe.value().records == 0;
        }
        const auto scan = airoxr::scan_action_log(path, prev, next, unanchored,
                                                  show ? print_entry : nullptr, nullptr);
        if (!scan) {
            std::fprintf(stderr, "airoxr-log: %s: %s\n", path, airoxr::to_string(scan.error()));
            return 2;
        }
        const airoxr::FileLogScan& s = scan.value();
        FILE* out = show ? stderr : stdout;
        if (s.records > 0) {
            std::fprintf(out, "airoxr-log: %s: %llu entries, sequences %llu-%llu%s\n", path,
                         static_cast<unsigned long long>(s.records),
                         static_cast<unsigned long long>(s.first_sequence),
                         static_cast<unsigned long long>(s.next_sequence - 1),
                         unanchored ? " (earlier entries were rotated away)" : "");
        } else {
            std::fprintf(out, "airoxr-log: %s: no entries\n", path);
        }
        if (s.torn_bytes != 0) {
            std::fprintf(out, "airoxr-log: %s: %llu bytes of an unfinished write at the end\n",
                         path, static_cast<unsigned long long>(s.torn_bytes));
        }
        if (s.broken) {
            std::fprintf(out,
                         "airoxr-log: %s: BROKEN at entry %llu (byte %llu): changed, removed or "
                         "out of order\n",
                         path, static_cast<unsigned long long>(s.records),
                         static_cast<unsigned long long>(s.valid_bytes));
            status = 1;
            break;
        }
        prev = s.last_hash;
        next = s.next_sequence;
    }
    if (status == 0) {
        std::fprintf(show ? stderr : stdout, "airoxr-log: intact\n");
    }
    return status;
}
