// SPDX-License-Identifier: Apache-2.0
// ActionLog: entries are chained by hash, tampering is detected and located,
// and the chain stays verifiable after the ring wraps.
#include <array>

#include "airoxr/action_log.hpp"
#include "airoxr/msg_containers.hpp"
#include "check.hpp"

namespace airoxr {
// Gives tests write access to entries, to simulate tampering.
struct ActionLogTestAccess {
    template <std::size_t N>
    static ActionRecord& entry(ActionLog<N>& log, std::size_t i) {
        return log.entries_[(log.head_ + i) % N];
    }
};
}  // namespace airoxr

namespace {

using airoxr::ActionLog;
using airoxr::ActionLogTestAccess;
using airoxr::ActionRecord;
using airoxr::Sha256Digest;

ActionRecord record(const char* action, const char* target) {
    ActionRecord r{};
    airoxr::msg_set(r.node, "test_node");
    airoxr::msg_set(r.action, action);
    airoxr::msg_set(r.target, target);
    r.action_class = ActionRecord::CLASS_ACTUATE;
    r.decision = ActionRecord::DECISION_DENY;
    airoxr::msg_set(r.reason, "not-armed");
    return r;
}

template <std::size_t N>
bool broken_at(const ActionLog<N>& log, std::size_t index) {
    const auto v = log.verify();
    return !v.has_value() && v.error() == index;
}

// Logs are static: an ActionRecord is a few hundred bytes, too many for a small stack.
ActionLog<8> g_log;
ActionLog<4> g_ring;

void test_chain() {
    ActionLog<8>& log = g_log;
    CHECK(log.size() == 0);
    CHECK(log.verify().has_value());

    const auto s0 = log.append(record("MotorEnable", "axis/0"));
    const auto s1 = log.append(record("MotorEnable", "axis/1"));
    const auto s2 = log.append(record("FlashFirmware", "node"));
    CHECK(s0.has_value() && s0.value() == 0);
    CHECK(s1.has_value() && s1.value() == 1);
    CHECK(s2.has_value() && s2.value() == 2);
    CHECK(log.size() == 3);

    CHECK(log.at(0).prev_hash == Sha256Digest{});
    CHECK(log.at(1).prev_hash == log.at(0).hash);
    CHECK(log.at(2).prev_hash == log.at(1).hash);
    CHECK(log.at(0).hash != Sha256Digest{});
    const auto h0 = airoxr::action_record_hash(log.at(0));
    CHECK(h0.has_value() && h0.value() == log.at(0).hash);
    CHECK(log.verify().has_value());
}

void test_tampering_is_located() {
    ActionLog<8>& log = g_log;  // three entries from test_chain

    // Edit a field of an old entry.
    ActionRecord& e1 = ActionLogTestAccess::entry(log, 1);
    const ActionRecord original = e1;
    airoxr::msg_set(e1.target, "axis/9");
    CHECK(broken_at(log, 1));
    e1 = original;
    CHECK(log.verify().has_value());

    // Change a decision and recompute its hash: the next link breaks instead.
    e1.decision = ActionRecord::DECISION_ALLOW;
    e1.hash = airoxr::action_record_hash(e1).value();
    CHECK(broken_at(log, 2));
    e1 = original;

    // Renumber an entry.
    ActionRecord& e2 = ActionLogTestAccess::entry(log, 2);
    const ActionRecord original2 = e2;
    e2.sequence = 7;
    CHECK(broken_at(log, 2));
    e2 = original2;

    // Flip one byte of the first entry's stored hash.
    ActionRecord& e0 = ActionLogTestAccess::entry(log, 0);
    e0.hash[5] ^= 0x01U;
    CHECK(broken_at(log, 0));
    e0.hash[5] ^= 0x01U;
    CHECK(log.verify().has_value());
}

void test_wrap_around() {
    ActionLog<4>& ring = g_ring;
    Sha256Digest hash_of_5{};
    for (int i = 0; i < 10; ++i) {
        CHECK(ring.append(record("Step", "axis/0")).has_value());
        if (i == 5) {
            hash_of_5 = ring.at(ring.size() - 1).hash;
        }
    }
    CHECK(ring.size() == 4);
    CHECK(ring.at(0).sequence == 6);
    CHECK(ring.at(3).sequence == 9);
    CHECK(ring.anchor() == hash_of_5);
    CHECK(ring.at(0).prev_hash == hash_of_5);
    CHECK(ring.verify().has_value());

    ActionRecord& oldest = ActionLogTestAccess::entry(ring, 0);
    airoxr::msg_set(oldest.action, "Stop");
    CHECK(broken_at(ring, 0));
}

void test_unencodable_record_is_refused() {
#ifndef CONFIG_AIROXR_MSG_FIXED_CONTAINERS
    // With std::string a too-long name fits the container but not the bound.
    ActionLog<4> log;
    ActionRecord r = record("MotorEnable", "axis/0");
    r.target.assign(65, 'x');
    const auto s = log.append(r);
    CHECK(!s.has_value() && s.error() == airoxr::LogError::kEncodeFailed);
    CHECK(log.size() == 0);
#endif
    CHECK_STREQ(airoxr::to_string(airoxr::LogError::kEncodeFailed), "encode-failed");
}

}  // namespace

AIROXR_TEST_MAIN(action_log) {
    test_chain();
    test_tampering_is_located();
    test_wrap_around();
    test_unencodable_record_is_refused();
    return airoxr::test::finish("test_action_log");
}
