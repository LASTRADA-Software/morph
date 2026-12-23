// SPDX-License-Identifier: Apache-2.0
//
// morph::offline::IReplayLedger: the op-id/exactly-once replay
// ledger promoted out of seven near-identical hand-written copies across five
// example rungs. See include/morph/offline/replay_ledger.hpp for the
// interface's own rationale and docs/spec/offline/offline.md for the
// disposition.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <morph/offline/apply_once.hpp>
#include <morph/offline/replay_ledger.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "replay_ledger_conformance.hpp"
#include "test_support.hpp"

using morph::offline::GuardedWrite;
using morph::offline::RecordOutcome;

namespace {

// A ledger that answers "never seen, never recorded" to everything -- the
// negative control invariant 7 asks every gate in this repository to carry:
// a check that cannot fail is not a check. See the [!shouldfail] case below.
class NoOpReplayLedger : public morph::offline::IReplayLedger {
protected:
    [[nodiscard]] std::optional<std::string> doLookup(std::string_view, std::string_view) const override {
        return std::nullopt;
    }
    [[nodiscard]] RecordOutcome doRecord(std::string_view, std::string_view, std::string) override {
        return RecordOutcome::Recorded;
    }
};

// A ledger that stores first-write-wins but reports every call as the winner: the one defect the record-outcome cases
// of the suite exist for, since a consumer would then commit a write that lost its race.
class AlwaysWinsReplayLedger : public morph::offline::IReplayLedger {
public:
    explicit AlwaysWinsReplayLedger(morph::exec::IExecutor& owner) : _inner{owner} {}

protected:
    [[nodiscard]] std::optional<std::string> doLookup(std::string_view scope, std::string_view opId) const override {
        return _inner.lookup(scope, opId);
    }
    [[nodiscard]] RecordOutcome doRecord(std::string_view scope, std::string_view opId, std::string payload) override {
        static_cast<void>(_inner.record(scope, opId, std::move(payload)));
        return RecordOutcome::Recorded;
    }

private:
    morph::offline::InMemoryReplayLedger _inner;
};

/// What a store holds after its transactions: the rows committed, and how each transaction ended.
struct Store {
    std::vector<std::string> rows;
    std::size_t commits = 0;
    std::size_t rollbacks = 0;
};

/// A transaction over a `Store`: rows written through it reach the store on `commit()`, and are dropped when it is
/// destroyed uncommitted.
class StoreTransaction {
public:
    explicit StoreTransaction(Store& store) : _store{&store} {}
    StoreTransaction(StoreTransaction const&) = delete;
    StoreTransaction& operator=(StoreTransaction const&) = delete;
    StoreTransaction(StoreTransaction&&) = delete;
    StoreTransaction& operator=(StoreTransaction&&) = delete;
    ~StoreTransaction() {
        if (!_committed) {
            ++_store->rollbacks;
        }
    }

    void write(std::string row) { _pending.push_back(std::move(row)); }

    void commit() {
        if (_failCommit) {
            throw std::runtime_error{"commit failed"};
        }
        for (auto& row : _pending) {
            _store->rows.push_back(std::move(row));
        }
        _committed = true;
        ++_store->commits;
    }

    /// Makes the next commit() throw before anything reaches the store.
    void failCommit() { _failCommit = true; }

private:
    Store* _store;
    std::vector<std::string> _pending;
    bool _committed = false;
    bool _failCommit = false;
};

/// One delivery of the operation @p opId: writes the row @p row and records it in @p ledger, through `applyOnce`.
/// @p beforeWrite runs between the lookup and the write, where a second delivery can win the race.
std::string deliver(Store& store, morph::offline::IReplayLedger& ledger, std::string const& opId,
                    std::string const& row, std::function<void()> const& beforeWrite = {}) {
    return morph::offline::applyOnce([&] { return ledger.lookup("scope", opId); },
                                     [&] {
                                         if (beforeWrite) {
                                             beforeWrite();
                                         }
                                         return StoreTransaction{store};
                                     },
                                     [&](StoreTransaction& transaction) {
                                         transaction.write(row);
                                         return GuardedWrite<std::string>{
                                             .outcome = ledger.record("scope", opId, row),
                                             .result = row,
                                         };
                                     });
}

}  // namespace

TEST_CASE("morph::offline::InMemoryReplayLedger: IReplayLedger conformance", "[replay_ledger]") {
    morph::test::checkReplayLedgerContract("InMemoryReplayLedger", [] {
        return std::make_unique<morph::offline::InMemoryReplayLedger>(morph::testing::storageOwner());
    });
}

// Invariant 7's negative control: a ledger whose lookup always reports
// "not decided" and whose record does nothing must make the conformance suite
// fail, not silently look conformant. Tagged [!shouldfail] -- Catch2 reports
// this case as PASSING the overall run precisely because its assertions fail,
// and would report the run as failing if this stub ever started satisfying
// the suite (the suite itself weakened into checking nothing).
TEST_CASE("morph::test::checkReplayLedgerContract rejects a no-op ledger", "[replay_ledger][!shouldfail]") {
    morph::test::checkReplayLedgerContract("NoOpReplayLedger", [] { return std::make_unique<NoOpReplayLedger>(); });
}

// The suite's record-outcome cases: a ledger that keeps the first payload but reports a repeat as a win passes every
// lookup check and must still fail the suite.
TEST_CASE("morph::test::checkReplayLedgerContract rejects a ledger that reports every record as won",
          "[replay_ledger][!shouldfail]") {
    morph::test::checkReplayLedgerContract("AlwaysWinsReplayLedger", [] {
        return std::make_unique<AlwaysWinsReplayLedger>(morph::testing::storageOwner());
    });
}

TEST_CASE("InMemoryReplayLedger: two independent instances do not share state", "[replay_ledger]") {
    morph::offline::InMemoryReplayLedger first{morph::testing::storageOwner()};
    const morph::offline::InMemoryReplayLedger second{morph::testing::storageOwner()};
    CHECK(first.record("scope", "k", "payload") == RecordOutcome::Recorded);
    CHECK(first.lookup("scope", "k").has_value());
    CHECK_FALSE(second.lookup("scope", "k").has_value());
}

TEST_CASE("InMemoryReplayLedger: distinct opIds under the same scope do not collide", "[replay_ledger]") {
    morph::offline::InMemoryReplayLedger ledger{morph::testing::storageOwner()};
    CHECK(ledger.record("scope", "a", "payload-a") == RecordOutcome::Recorded);
    CHECK(ledger.record("scope", "b", "payload-b") == RecordOutcome::Recorded);
    REQUIRE(ledger.lookup("scope", "a").has_value());
    REQUIRE(ledger.lookup("scope", "b").has_value());
    CHECK(*ledger.lookup("scope", "a") == "payload-a");
    CHECK(*ledger.lookup("scope", "b") == "payload-b");
}

// ── applyOnce ────────────────────────────────────────────────────────────────

// Mutation: answer an earlier entry without returning (the write runs again and the store holds two rows).
TEST_CASE("applyOnce: an id already recorded answers its result and writes nothing", "[replay_ledger][apply_once]") {
    morph::offline::InMemoryReplayLedger ledger{morph::testing::storageOwner()};
    Store store;
    CHECK(deliver(store, ledger, "op-1", "first") == "first");
    CHECK(deliver(store, ledger, "op-1", "second") == "first");
    CHECK(store.rows == std::vector<std::string>{"first"});
    CHECK(store.commits == 1U);
    CHECK(store.rollbacks == 0U);
}

// Mutation: commit on AlreadyRecorded (the loser's row is kept beside the winner's); return the loser's own result
// instead of looking the winner up (the loser answers "loser").
TEST_CASE("applyOnce: a delivery that loses the race between lookup and write rolls back and answers the winner",
          "[replay_ledger][apply_once]") {
    morph::offline::InMemoryReplayLedger ledger{morph::testing::storageOwner()};
    Store store;
    std::string winner;
    auto const loser = deliver(store, ledger, "op-1", "loser", [&] {
        // A second delivery of the same id records first, after the loser's lookup missed.
        winner = deliver(store, ledger, "op-1", "winner");
    });
    CHECK(winner == "winner");
    CHECK(loser == "winner");
    CHECK(store.rows == std::vector<std::string>{"winner"});
    CHECK(store.commits == 1U);
    CHECK(store.rollbacks == 1U);
    CHECK(ledger.lookup("scope", "op-1") == std::optional<std::string>{"winner"});
}

// Mutation: catch the write's throw and commit (the half-written row is kept); swallow it (no throw is seen).
TEST_CASE("applyOnce: a write that throws inside the transaction leaves nothing behind",
          "[replay_ledger][apply_once]") {
    morph::offline::InMemoryReplayLedger ledger{morph::testing::storageOwner()};
    Store store;
    auto const throwing = [&] {
        return morph::offline::applyOnce([&] { return ledger.lookup("scope", "op-1"); },
                                         [&] { return StoreTransaction{store}; },
                                         [&](StoreTransaction& transaction) -> GuardedWrite<std::string> {
                                             transaction.write("half");
                                             throw std::runtime_error{"host write failed"};
                                         });
    };
    CHECK_THROWS_WITH(throwing(), "host write failed");
    CHECK(store.rows.empty());
    CHECK(store.commits == 0U);
    CHECK(store.rollbacks == 1U);
    CHECK_FALSE(ledger.lookup("scope", "op-1").has_value());
    // The id is still free: the next delivery applies it.
    CHECK(deliver(store, ledger, "op-1", "retry") == "retry");
    CHECK(store.rows == std::vector<std::string>{"retry"});
}

TEST_CASE("applyOnce: a throw from the lookup, from begin or from commit propagates and keeps nothing",
          "[replay_ledger][apply_once]") {
    Store store;
    SECTION("the lookup throws: no transaction is opened") {
        auto const call = [&] {
            return morph::offline::applyOnce(
                []() -> std::optional<std::string> { throw std::runtime_error{"lookup failed"}; },
                [&] { return StoreTransaction{store}; },
                [](StoreTransaction&) {
                    return GuardedWrite<std::string>{.outcome = RecordOutcome::Recorded, .result = "x"};
                });
        };
        CHECK_THROWS_WITH(call(), "lookup failed");
        CHECK(store.commits + store.rollbacks == 0U);
    }
    SECTION("begin throws") {
        auto const call = [&] {
            return morph::offline::applyOnce([] { return std::optional<std::string>{}; },
                                             [&]() -> StoreTransaction { throw std::runtime_error{"begin failed"}; },
                                             [](StoreTransaction&) {
                                                 return GuardedWrite<std::string>{.outcome = RecordOutcome::Recorded,
                                                                                  .result = "x"};
                                             });
        };
        CHECK_THROWS_WITH(call(), "begin failed");
        CHECK(store.rows.empty());
    }
    SECTION("commit throws: the transaction is rolled back") {
        auto const call = [&] {
            return morph::offline::applyOnce(
                [] { return std::optional<std::string>{}; }, [&] { return StoreTransaction{store}; },
                [](StoreTransaction& transaction) {
                    transaction.write("row");
                    transaction.failCommit();
                    return GuardedWrite<std::string>{.outcome = RecordOutcome::Recorded, .result = "row"};
                });
        };
        CHECK_THROWS_WITH(call(), "commit failed");
        CHECK(store.rows.empty());
        CHECK(store.rollbacks == 1U);
    }
}

// Mutation: return a default Result when the second lookup misses, or commit a won write that has no result.
TEST_CASE("applyOnce: a guard and a lookup that disagree are a GuardedWriteError, after the rollback",
          "[replay_ledger][apply_once]") {
    Store store;
    auto const never = [] { return std::optional<std::string>{}; };
    SECTION("lost, and the second lookup finds no winner") {
        auto const call = [&] {
            return morph::offline::applyOnce(
                never, [&] { return StoreTransaction{store}; },
                [](StoreTransaction& transaction) {
                    transaction.write("row");
                    return GuardedWrite<std::string>{.outcome = RecordOutcome::AlreadyRecorded, .result = {}};
                });
        };
        CHECK_THROWS_AS(call(), morph::offline::GuardedWriteError);
    }
    SECTION("won, with no result") {
        auto const call = [&] {
            return morph::offline::applyOnce(
                never, [&] { return StoreTransaction{store}; },
                [](StoreTransaction& transaction) {
                    transaction.write("row");
                    return GuardedWrite<std::string>{.outcome = RecordOutcome::Recorded, .result = {}};
                });
        };
        CHECK_THROWS_AS(call(), morph::offline::GuardedWriteError);
    }
    CHECK(store.rows.empty());
    CHECK(store.commits == 0U);
    CHECK(store.rollbacks == 1U);
}

// Mutation: treat NotKeyed as a lost race (the second lookup finds nothing and throws).
TEST_CASE("applyOnce: an unkeyed write is applied every time", "[replay_ledger][apply_once]") {
    morph::offline::InMemoryReplayLedger ledger{morph::testing::storageOwner()};
    Store store;
    CHECK(deliver(store, ledger, "", "a") == "a");
    CHECK(deliver(store, ledger, "", "b") == "b");
    CHECK(store.rows == std::vector<std::string>{"a", "b"});
    CHECK_FALSE(ledger.lookup("scope", "").has_value());
}
