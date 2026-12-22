// SPDX-License-Identifier: Apache-2.0

/// @file
/// @brief Shared `IReplayLedger` conformance checks, run against every
///        implementation morph ships.
///
/// Mirrors `tests/offline_queue_conformance.hpp`'s shape: a header of plain
/// functions rather than `TEST_CASE`s, so a new implementation — including one
/// living in an example rung, outside this repository's own test binary —
/// gets the whole suite by adding one call. Pins the interface-level
/// guarantees documented on `IReplayLedger`
/// (`include/morph/offline/replay_ledger.hpp`): the round trip, scope
/// isolation, the empty-`opId` floor, first-write-wins, and the
/// `RecordOutcome` each `record()` reports.
///
/// This suite is a *negative* control target too: `tests/test_replay_ledger.cpp`
/// runs it against a stub whose `lookup`/`record` do nothing, and against one
/// that reports every `record()` as won, both tagged `[!shouldfail]`, so a
/// future edit that weakens these checks into something either can pass is
/// caught here rather than discovered later against a real implementation.

#pragma once

#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <memory>
#include <morph/offline/replay_ledger.hpp>
#include <optional>
#include <string>

namespace morph::test {

/// @brief Makes a fresh, empty ledger. Each call must yield an independent store.
using ReplayLedgerFactory = std::function<std::unique_ptr<morph::offline::IReplayLedger>()>;

/// @brief Asserts the full `IReplayLedger` contract on one implementation.
///
/// @param name Implementation name, reported on failure.
/// @param make Factory producing a fresh, empty ledger.
inline void checkReplayLedgerContract(const std::string& name, const ReplayLedgerFactory& make) {
    using ::morph::offline::RecordOutcome;
    INFO("implementation under test: " << name);

    // ── An id never recorded is never reported as decided ──────────────────
    {
        auto ledger = make();
        CHECK_FALSE(ledger->lookup("scope", "never-seen").has_value());
    }

    // ── Round trip: record, then look the same (scope, opId) back up ───────
    {
        auto ledger = make();
        CHECK(ledger->record("scope", "k", "payload") == RecordOutcome::Recorded);
        auto const hit = ledger->lookup("scope", "k");
        REQUIRE(hit.has_value());
        CHECK(*hit == "payload");
    }

    // ── Scope isolation: the same opId under a different scope is a miss ───
    {
        auto ledger = make();
        CHECK(ledger->record("scope", "k", "payload") == RecordOutcome::Recorded);
        CHECK_FALSE(ledger->lookup("otherScope", "k").has_value());
        // The same id under another scope is an entry of its own, so recording
        // it there wins as well, and neither entry changes the other.
        CHECK(ledger->record("otherScope", "k", "other") == RecordOutcome::Recorded);
        CHECK(ledger->lookup("otherScope", "k") == std::optional<std::string>{"other"});
        CHECK(ledger->lookup("scope", "k") == std::optional<std::string>{"payload"});
    }

    // ── The empty scope is a valid, distinct partition, not "no scope" ─────
    {
        auto ledger = make();
        CHECK(ledger->record("", "k", "bare-key payload") == RecordOutcome::Recorded);
        auto const bareHit = ledger->lookup("", "k");
        REQUIRE(bareHit.has_value());
        CHECK(*bareHit == "bare-key payload");
        // Recording under a real scope with the same id must not collide with
        // the empty-scope entry above -- confirms the empty scope is compared
        // like any other string, not treated as a wildcard.
        CHECK_FALSE(ledger->lookup("scope", "k").has_value());
    }

    // ── An empty opId is never reported as decided, even after record() ────
    //
    // The interface's own floor: an empty id is not an identity, so recording
    // one must store nothing and say so, however often it is repeated.
    {
        auto ledger = make();
        CHECK_FALSE(ledger->lookup("scope", "").has_value());
        CHECK(ledger->record("scope", "", "should never be stored") == RecordOutcome::NotKeyed);
        CHECK_FALSE(ledger->lookup("scope", "").has_value());
        CHECK(ledger->record("scope", "", "again") == RecordOutcome::NotKeyed);
        CHECK_FALSE(ledger->lookup("scope", "").has_value());
    }

    // ── A skip-only caller's empty payload round-trips as a hit, not a miss ─
    //
    // `lookup()`'s own doc comment: the returned value is engaged (a hit) even
    // when the payload itself is empty -- a skip-only consumer's whole point
    // is "was this seen", never looking at the string. `has_value()` is the
    // one bit that must never be conflated with "the string happens to be
    // empty".
    {
        auto ledger = make();
        CHECK(ledger->record("scope", "k", "") == RecordOutcome::Recorded);
        auto const hit = ledger->lookup("scope", "k");
        REQUIRE(hit.has_value());
        CHECK(hit->empty());
    }

    // ── record() is idempotent: first-write-wins, and the repeat reports it lost
    //
    // The repeat must not throw: a consumer that guards a write with it learns
    // of a lost race from AlreadyRecorded alone, and rolls that write back.
    {
        auto ledger = make();
        CHECK(ledger->record("scope", "k", "first") == RecordOutcome::Recorded);
        auto repeated = RecordOutcome::Recorded;
        CHECK_NOTHROW(repeated = ledger->record("scope", "k", "second"));
        CHECK(repeated == RecordOutcome::AlreadyRecorded);
        auto const hit = ledger->lookup("scope", "k");
        REQUIRE(hit.has_value());
        CHECK(*hit == "first");
    }
}

}  // namespace morph::test
