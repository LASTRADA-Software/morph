// SPDX-License-Identifier: Apache-2.0

#include <sqlite3.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cerrno>
#include <chrono>
#include <core/platform/Clock.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <morph/core/executor.hpp>
#include <morph/core/file_io_ops.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/observability.hpp>
#include <morph/core/owner_strand.hpp>
#include <morph/offline/sqlite_offline_queue.hpp>
#include <morph/offline/sync_worker.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../offline_queue_conformance.hpp"
#include "../test_support.hpp"

namespace {

std::filesystem::path tempDbPath() {
    static std::atomic<int> counter{0};
    auto const now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
           ("morph_sqlite_offline_queue_test_" + std::to_string(now) + "_" + std::to_string(++counter) + ".db");
}

void removeDbFiles(const std::filesystem::path& path) {
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + "-wal");
    std::filesystem::remove(path.string() + "-shm");
}

}  // namespace

TEST_CASE("morph::offline::SqliteOfflineQueue: items survive destroying and reopening over the same file",
          "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);

    uint64_t id1 = 0;
    uint64_t id2 = 0;
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        id1 = queue.enqueue("payload-1", "key-1");
        id2 = queue.enqueue("payload-2");
        queue.setAttempts(id2, 2);
    }
    {
        morph::offline::SqliteOfflineQueue const queue{morph::testing::storageOwner(), dbPath};
        auto items = queue.drain();
        REQUIRE(items.size() == 2);
        REQUIRE(items[0].id == id1);
        REQUIRE(items[0].payload == "payload-1");
        REQUIRE(items[0].idempotencyKey == "key-1");
        REQUIRE(items[0].attempts == 0);
        REQUIRE(items[1].id == id2);
        REQUIRE(items[1].payload == "payload-2");
        REQUIRE(items[1].attempts == 2);
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: item survives a crash between drain() and markDone()", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);

    uint64_t enqueuedId = 0;
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        enqueuedId = queue.enqueue("payload");
        auto items = queue.drain();
        REQUIRE(items.size() == 1);
        // Simulate a crash: the replay side effect notionally ran, but the
        // process dies before markDone() -- the queue is destroyed without it.
    }
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        auto items = queue.drain();
        REQUIRE(items.size() == 1);
        REQUIRE(items[0].id == enqueuedId);
        queue.markDone(enqueuedId);
        REQUIRE(queue.drain().empty());
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: re-enqueue with the same idempotencyKey is deduplicated", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};

        auto id1 = queue.enqueue("first-payload", "op-123");
        auto id2 = queue.enqueue("second-payload", "op-123");

        REQUIRE(id1 == id2);
        auto items = queue.drain();
        REQUIRE(items.size() == 1);
        REQUIRE(items[0].payload == "first-payload");  // first write wins
    }

    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: empty idempotencyKey items are never deduplicated", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};

        (void)queue.enqueue("a");
        (void)queue.enqueue("b");

        REQUIRE(queue.drain().size() == 2);
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue + SyncWorker: poison item dead-letters across a simulated restart",
          "[sqlite][sync]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);

    uint64_t enqueuedId = 0;
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        enqueuedId = queue.enqueue("poison-payload");
    }

    auto alwaysFail = [](const std::string&) { return false; };

    // 3 pre-restart run() calls persist attempts == 3 in the database.
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, alwaysFail};
        morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
        morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
        morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
        auto items = queue.drain();
        REQUIRE(items.size() == 1);
        REQUIRE(items[0].attempts == 3);
    }

    // "Restart": brand-new SqliteOfflineQueue + brand-new SyncWorker over the
    // same file -- the in-memory _attempts map is gone; only the persisted
    // `attempts` column survives.
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        std::vector<morph::offline::QueueItem> deadLettered;
        morph::offline::SyncWorker worker{
            morph::testing::inlineOwner(), queue, alwaysFail,
            [&](const morph::offline::QueueItem& item) { deadLettered.push_back(item); }};

        auto result1 = morph::testing::awaitAnswer(
            [&](morph::exec::IExecutor& reply) { return worker.run(reply); });  // 4th cumulative attempt
        REQUIRE(result1.failed == 1);
        auto result2 = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) {
            return worker.run(reply);
        });  // 5th cumulative attempt -> dead-letters
        REQUIRE(result2.deadLettered == 1);
        REQUIRE(deadLettered.size() == 1);
        REQUIRE(deadLettered[0].id == enqueuedId);
        REQUIRE(deadLettered[0].attempts == 5);
        REQUIRE(queue.drain().empty());
    }
    removeDbFiles(dbPath);
}

// ── Coverage: maxDepth / overflow policy ───────────────────────

TEST_CASE("morph::offline::SqliteOfflineQueue: enqueue at maxDepth throws OfflineQueueFullError",
          "[sqlite][overflow]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, 2};
        (void)queue.enqueue("a");
        (void)queue.enqueue("b");
        REQUIRE_THROWS_AS(queue.enqueue("c"), morph::offline::OfflineQueueFullError);
        REQUIRE(queue.drain().size() == 2);
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: maxDepth survives destroying and reopening over the same file",
          "[sqlite][overflow]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, 1};
        (void)queue.enqueue("a");
        REQUIRE_THROWS_AS(queue.enqueue("b"), morph::offline::OfflineQueueFullError);
    }
    {
        // Reopened with the same maxDepth argument -- still enforced. maxDepth
        // is a per-construction parameter, not persisted in the database itself.
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, 1};
        REQUIRE(queue.drain().size() == 1);
        REQUIRE_THROWS_AS(queue.enqueue("b"), morph::offline::OfflineQueueFullError);
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: size() matches COUNT(*) against the table", "[sqlite][overflow]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        REQUIRE(queue.size() == 0);
        (void)queue.enqueue("a");
        (void)queue.enqueue("b");
        (void)queue.enqueue("c");
        REQUIRE(queue.size() == 3);

        // Cross-check via a raw query against the same database file.
        sqlite3* raw = nullptr;
        REQUIRE(sqlite3_open(dbPath.string().c_str(), &raw) == SQLITE_OK);
        sqlite3_stmt* stmt = nullptr;
        REQUIRE(sqlite3_prepare_v2(raw, "SELECT COUNT(*) FROM morph_offline_queue;", -1, &stmt, nullptr) == SQLITE_OK);
        REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
        auto const rawCount = static_cast<std::size_t>(sqlite3_column_int64(stmt, 0));
        sqlite3_finalize(stmt);
        sqlite3_close(raw);

        REQUIRE(rawCount == queue.size());
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: enqueued_at is stamped from the injected wall clock", "[sqlite]") {
    using Queue = morph::offline::SqliteOfflineQueue;
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        core::platform::ManualWallClock clock{std::chrono::system_clock::time_point{std::chrono::milliseconds{7'000}}};
        Queue queue{morph::testing::storageOwner(),
                    dbPath,
                    std::nullopt,
                    {},
                    Queue::Synchronous::normal,
                    std::chrono::milliseconds{Queue::kBusyTimeoutMillis},
                    clock};
        (void)queue.enqueue("unkeyed");
        clock.advance(std::chrono::milliseconds{5});
        (void)queue.enqueue("keyed", "key-1");

        sqlite3* raw = nullptr;
        REQUIRE(sqlite3_open(dbPath.string().c_str(), &raw) == SQLITE_OK);
        sqlite3_stmt* stmt = nullptr;
        REQUIRE(sqlite3_prepare_v2(raw, "SELECT enqueued_at FROM morph_offline_queue ORDER BY id;", -1, &stmt,
                                   nullptr) == SQLITE_OK);
        std::vector<std::int64_t> stamps;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            stamps.push_back(sqlite3_column_int64(stmt, 0));
        }
        sqlite3_finalize(stmt);
        sqlite3_close(raw);

        REQUIRE(stamps == std::vector<std::int64_t>{7'000, 7'005});
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: a dedup hit at capacity is rejected (documented conservatism)",
          "[sqlite][overflow]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, 1};
        (void)queue.enqueue("first-payload", "op-1");
        // The keyed path checks capacity BEFORE attempting the insert, so a
        // call that would otherwise resolve to a dedup hit (inserting
        // nothing) is still rejected once the queue is full -- documented
        // conservatism, not a bug.
        REQUIRE_THROWS_AS(queue.enqueue("second-payload", "op-1"), morph::offline::OfflineQueueFullError);
        REQUIRE(queue.drain().size() == 1);
    }
    removeDbFiles(dbPath);
}

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::offline::SqliteOfflineQueue: enqueue at maxDepth emits queueOverflow metric",
          "[sqlite][overflow][observability]") {
    morph::observe::ScopedObserveOverride guard;
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, 1};
        (void)queue.enqueue("a");

        std::vector<double> samples;
        morph::observe::setMetricSink([&](const morph::observe::MetricEvent& evt) {
            if (evt.metric == morph::observe::Metric::queueOverflow) {
                samples.push_back(evt.value);
            }
        });

        REQUIRE_THROWS_AS(queue.enqueue("b"), morph::offline::OfflineQueueFullError);
        REQUIRE(samples.size() == 1);
        REQUIRE(samples[0] == 1.0);
    }
    removeDbFiles(dbPath);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

// ── IOfflineQueue conformance ─────────────────────────────────────────────────
//
// `SqliteOfflineQueue` deduplicates a non-empty idempotency key via the partial
// unique index `ix_queue_idem`. That is a permitted strengthening of the
// `IOfflineQueue` contract, declared here so the shared suite asserts it rather
// than tolerating either behaviour.

TEST_CASE("morph::offline::SqliteOfflineQueue: IOfflineQueue idempotency-key conformance", "[sqlite]") {
    std::vector<std::filesystem::path> created;
    morph::test::checkIdempotencyKeyContract("SqliteOfflineQueue", morph::test::KeyDedup::onPendingItems, [&created] {
        auto dbPath = tempDbPath();
        removeDbFiles(dbPath);
        created.push_back(dbPath);
        return std::make_unique<morph::offline::SqliteOfflineQueue>(morph::testing::storageOwner(), dbPath);
    });
    for (auto const& dbPath : created) {
        removeDbFiles(dbPath);
    }
}

TEST_CASE("morph::offline::SqliteOfflineQueue: the idempotency-key contract survives a reopen", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    morph::test::checkIdempotencyKeyContractAcrossReopen(
        "SqliteOfflineQueue", morph::test::KeyDedup::onPendingItems, [&dbPath] {
            return std::make_unique<morph::offline::SqliteOfflineQueue>(morph::testing::storageOwner(), dbPath);
        });
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: a NUL-bearing payload and key round-trip intact", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    auto const open = [&dbPath] {
        return std::make_unique<morph::offline::SqliteOfflineQueue>(morph::testing::storageOwner(), dbPath);
    };
    morph::test::checkNulPayloadRoundTrip("SqliteOfflineQueue", open, open);
    removeDbFiles(dbPath);
}

// ── setIdempotencyKey on a conflicting key ───────────────────────
//
// The protected hook is reached only through the *base* default
// `IOfflineQueue::enqueue(payload, key)`, which inserts first and stamps
// second. On a key a pending row already holds, the partial unique index
// rejects the stamp. It used to throw, while this same class's own
// `enqueue(payload, key)` resolved the identical conflict silently by keeping
// the existing row — one conflict, two answers.
//
// The scope-qualified call below is how the base default is reached; it mirrors
// tests/test_file_offline_queue.cpp's existing scope-qualified case for the
// sibling implementation.

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("morph::offline::SqliteOfflineQueue: a conflicting setIdempotencyKey does not throw", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        auto const first = queue.enqueue("payload-A", "K1");

        // Base-qualified: insert, then stamp a key "K1" already holds.
        std::uint64_t viaBase = 0;
        CHECK_NOTHROW(viaBase = queue.morph::offline::IOfflineQueue::enqueue("payload-B", "K1"));

        // The row the base default inserted exists either way — the stamp is
        // what conflicts, and it is skipped rather than raised. The pre-existing
        // keyed row keeps both its key and its payload.
        auto const items = queue.drain();
        REQUIRE(items.size() == 2);

        auto const firstItem = std::ranges::find_if(items, [first](auto const& i) { return i.id == first; });
        REQUIRE(firstItem != items.end());
        CHECK(firstItem->payload == "payload-A");
        CHECK(firstItem->idempotencyKey == "K1");

        // The newly-inserted row is present and unkeyed: the conflict cost it
        // its key, not its existence. It is *not* a dedup hit — the base path
        // cannot produce one, since it has already inserted by the time it
        // stamps. Callers wanting dedup use the virtual two-arg enqueue.
        auto const secondItem = std::ranges::find_if(items, [viaBase](auto const& i) { return i.id == viaBase; });
        REQUIRE(secondItem != items.end());
        CHECK(secondItem->payload == "payload-B");
        CHECK(secondItem->idempotencyKey.empty());
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: a non-conflicting setIdempotencyKey still stamps", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        (void)queue.enqueue("payload-A", "K1");
        // Control: without it, the case above would pass against a hook that
        // silently stamped nothing at all.
        auto const fresh = queue.morph::offline::IOfflineQueue::enqueue("payload-B", "K2");
        auto const items = queue.drain();
        auto const item = std::ranges::find_if(items, [fresh](auto const& i) { return i.id == fresh; });
        REQUIRE(item != items.end());
        CHECK(item->idempotencyKey == "K2");
    }
    removeDbFiles(dbPath);
}

// ── Constructor failure paths (Task 12, findings #1/#2) ────────────────────

TEST_CASE("morph::offline::SqliteOfflineQueue: construction throws if sqlite3_open() cannot open the file",
          "[sqlite]") {
    // sqlite3_open()'s default flags (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)
    // fail with SQLITE_CANTOPEN when the parent directory does not exist -- no
    // fault injection seam needed, exact mirror of FileOfflineQueue's own
    // nonexistent-directory technique for its own throw-on-open-failure test.
    auto const path = std::filesystem::path{"/no/such/directory/at/all/q.db"};
    REQUIRE_THROWS_AS(morph::offline::SqliteOfflineQueue(morph::testing::storageOwner(), path),
                      morph::offline::SqliteOfflineQueueError);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: construction throws if the schema-setup PRAGMA fails", "[sqlite]") {
    // sqlite3_open() succeeds lazily without validating the file format --
    // pre-create a plain-text file at the path first. sqlite3_open() itself
    // succeeds, but the very first schema-setup statement
    // (PRAGMA journal_mode=WAL;) fails with SQLite's own "file is not a
    // database" error inside execOrThrow(), which throws and is caught by
    // the constructor's own catch (...) block, closing _db and rethrowing.
    // Closes both line clusters in one test: execOrThrow's own throw and the
    // constructor's wrapping catch block.
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        std::ofstream notADatabase{dbPath};
        notADatabase << "not a database";
    }
    REQUIRE_THROWS_AS(morph::offline::SqliteOfflineQueue(morph::testing::storageOwner(), dbPath),
                      morph::offline::SqliteOfflineQueueError);
    removeDbFiles(dbPath);
}

// ── maxDepth() accessor (Task 12, finding #10) ─────────────────────────────

TEST_CASE("morph::offline::SqliteOfflineQueue: maxDepth() reports the configured cap", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue const queue{morph::testing::storageOwner(), dbPath, 5};
        REQUIRE(queue.maxDepth() == 5);
    }
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: maxDepth() reports nullopt when unbounded", "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue const queue{morph::testing::storageOwner(), dbPath};
        REQUIRE_FALSE(queue.maxDepth().has_value());
    }
    removeDbFiles(dbPath);
}

// ── Second-connection cluster (Task 12, findings #5/#6/#9) ─────────────────
//
// Three findings share one seam: a second raw sqlite3 connection to the same
// database file, opened alongside the SqliteOfflineQueue instance under
// test. Each of stepOrThrow()'s, prepare()'s, and drain()'s own
// non-ROW/DONE-step error branches is unreachable through this class's own
// single-connection, single-mutex API alone -- reaching them needs a
// genuinely separate connection racing (or, for #6/#5, having already
// altered the schema) against the first. Mechanisms below were verified via
// a standalone compiled probe against this exact SQLite build (3.51.0)
// before being written up as Catch2 cases, per the corrected task-11 audit.

TEST_CASE(
    "morph::offline::SqliteOfflineQueue: enqueue surfaces SQLITE_BUSY from a second connection's "
    "BEGIN IMMEDIATE transaction",
    "[sqlite]") {
    // Finding #9. A single-instance mutex serialises this class's own calls,
    // but does nothing for lock contention from a genuinely separate
    // connection -- a second raw sqlite3 connection holding an exclusive
    // write lock via BEGIN IMMEDIATE deterministically makes the first
    // instance's own write-statement step() return SQLITE_BUSY.
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    // busyTimeout 0 -- this case is about SQLITE_BUSY *surfacing*, and the
    // default 5s timeout would make it surface five seconds later while still
    // passing, turning a sub-millisecond assertion into a stall that says
    // nothing more than this one does.
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(),
                                                 dbPath,
                                                 std::nullopt,
                                                 {},
                                                 morph::offline::SqliteOfflineQueue::Synchronous::normal,
                                                 std::chrono::milliseconds{0}};
        (void)queue.enqueue("seed");

        sqlite3* second = nullptr;
        REQUIRE(sqlite3_open(dbPath.string().c_str(), &second) == SQLITE_OK);
        char* err = nullptr;
        REQUIRE(sqlite3_exec(second, "BEGIN IMMEDIATE;", nullptr, nullptr, &err) == SQLITE_OK);

        REQUIRE_THROWS_AS(queue.enqueue("blocked-by-second-connection"), morph::offline::SqliteOfflineQueueError);

        REQUIRE(sqlite3_exec(second, "ROLLBACK;", nullptr, nullptr, &err) == SQLITE_OK);
        sqlite3_close(second);
    }
    removeDbFiles(dbPath);
}

TEST_CASE(
    "morph::offline::SqliteOfflineQueue: a second connection's DROP TABLE surfaces drain()'s own "
    "step()-level SQLITE_ERROR, then prepare()'s own failure on a later call",
    "[sqlite]") {
    // Findings #5 and #6, sharing one setup. After a second connection drops
    // the table, the first statement compiled against the stale schema still
    // compiles (the connection's cached schema cookie has not been invalidated
    // yet), and its step() returns SQLITE_ERROR, not SQLITE_ROW/SQLITE_DONE
    // (finding #5, drain()'s own branch). From then on the connection knows the
    // new schema: a statement compiled before fails when it is stepped, and one
    // compiled now fails to compile with "no such table" (finding #6).
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        (void)queue.enqueue("seed");

        {
            sqlite3* second = nullptr;
            REQUIRE(sqlite3_open(dbPath.string().c_str(), &second) == SQLITE_OK);
            char* err = nullptr;
            REQUIRE(sqlite3_exec(second, "DROP TABLE morph_offline_queue;", nullptr, nullptr, &err) == SQLITE_OK);
            sqlite3_close(second);
        }

        // Finding #5: drain()'s prepare() succeeds (stale cached schema), but its
        // own first sqlite3_step() returns SQLITE_ERROR rather than
        // SQLITE_ROW/SQLITE_DONE.
        bool drainThrew = false;
        try {
            (void)queue.drain();
        } catch (const morph::offline::SqliteOfflineQueueError& exc) {
            drainThrew = true;
            CHECK(std::string{exc.what()}.contains("drain failed part-way through"));
        }
        REQUIRE(drainThrew);

        // The unkeyed insert was compiled for the seed row: it fails in its step.
        bool stepThrew = false;
        try {
            (void)queue.enqueue("after-drop");
        } catch (const morph::offline::SqliteOfflineQueueError& exc) {
            stepThrew = true;
            CHECK(std::string{exc.what()}.contains("enqueue failed"));
        }
        REQUIRE(stepThrew);

        // Finding #6: the keyed insert has not been compiled yet, and now cannot be.
        bool enqueueThrew = false;
        try {
            (void)queue.enqueue("after-drop", "key");
        } catch (const morph::offline::SqliteOfflineQueueError& exc) {
            enqueueThrew = true;
            CHECK(std::string{exc.what()}.contains("prepare failed"));
        }
        REQUIRE(enqueueThrew);
    }

    removeDbFiles(dbPath);
}

// ── The row count is read, or the call throws ───────────────────────────────
//
// `COUNT(*)` is the one statement whose result is a column, and a column read
// without `SQLITE_ROW` is undefined (in practice 0). A second connection
// replaces the table with a view whose rows fail to evaluate, so the count's
// step fails while an unkeyed insert, routed through an INSTEAD OF trigger,
// still succeeds: the case where a count read as 0 admits an enqueue past the
// cap instead of merely failing a statement later.

namespace {
struct CountFails {
    std::filesystem::path dbPath = tempDbPath();
    std::unique_ptr<morph::offline::SqliteOfflineQueue> queue;

    explicit CountFails(std::optional<std::size_t> maxDepth) {
        removeDbFiles(dbPath);
        queue = std::make_unique<morph::offline::SqliteOfflineQueue>(morph::testing::storageOwner(), dbPath, maxDepth);
        (void)queue->enqueue("not json");
        sqlite3* second = nullptr;
        REQUIRE(sqlite3_open(dbPath.string().c_str(), &second) == SQLITE_OK);
        char* err = nullptr;
        // json() raises "malformed JSON" for the seed row's payload, at step time.
        REQUIRE(sqlite3_exec(second,
                             "ALTER TABLE morph_offline_queue RENAME TO real_queue;"
                             "CREATE VIEW morph_offline_queue AS SELECT * FROM real_queue "
                             "  WHERE json(payload) IS NOT NULL;"
                             "CREATE TRIGGER forward INSTEAD OF INSERT ON morph_offline_queue BEGIN "
                             "  INSERT INTO real_queue (payload, idempotency_key, attempts, enqueued_at) "
                             "  VALUES (NEW.payload, NEW.idempotency_key, NEW.attempts, NEW.enqueued_at); END;",
                             nullptr, nullptr, &err) == SQLITE_OK);
        sqlite3_close(second);
    }
    ~CountFails() {
        queue.reset();
        removeDbFiles(dbPath);
    }
    CountFails(const CountFails&) = delete;
    CountFails& operator=(const CountFails&) = delete;
    CountFails(CountFails&&) = delete;
    CountFails& operator=(CountFails&&) = delete;

    /// Rows in the real table, read past the view.
    [[nodiscard]] std::int64_t realRows() const {
        sqlite3* reader = nullptr;
        REQUIRE(sqlite3_open(dbPath.string().c_str(), &reader) == SQLITE_OK);
        sqlite3_stmt* stmt = nullptr;
        REQUIRE(sqlite3_prepare_v2(reader, "SELECT COUNT(*) FROM real_queue;", -1, &stmt, nullptr) == SQLITE_OK);
        REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
        std::int64_t const rows = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
        sqlite3_close(reader);
        return rows;
    }
};
}  // namespace

TEST_CASE("morph::offline::SqliteOfflineQueue: size() throws when the row count cannot be read", "[sqlite]") {
    CountFails const fixture{std::nullopt};
    CHECK_THROWS_AS(fixture.queue->size(), morph::offline::SqliteOfflineQueueError);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: the maxDepth check refuses when the row count cannot be read",
          "[sqlite][overflow]") {
    // One row against a cap of one: the queue is full.
    CountFails const fixture{std::size_t{1}};
    CHECK_THROWS_AS(fixture.queue->enqueue("over-cap"), morph::offline::SqliteOfflineQueueError);
    CHECK(fixture.realRows() == 1);
}

// ── The path reaches SQLite as UTF-8 ─────────────────────────────────────────
//
// SQLite takes UTF-8 file names. A path converted any other way (the active
// code page, on Windows) names a different file, or cannot be converted at
// all. The directory name is fixed here, not derived from the host, and mixes
// a character most single-byte code pages hold, one only some do, and one
// none does.

TEST_CASE("morph::offline::SqliteOfflineQueue: a non-ASCII path opens the file at that path", "[sqlite]") {
    std::filesystem::path const dir =
        std::filesystem::temp_directory_path() / std::filesystem::path{u8"morph_sqlite_caf\u00e9_\u0416_\u65e5\u672c"};
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::filesystem::path const dbPath = dir / std::filesystem::path{u8"queue_\u00e9\u65e5.db"};

    std::vector<std::filesystem::path> syncedPaths;
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [&syncedPaths](const std::filesystem::path& syncDir) {
        syncedPaths.push_back(syncDir);
        return 0;
    };
    uint64_t itemId = 0;
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, std::nullopt, ioOps};
        itemId = queue.enqueue("payload", "K1");
    }
    CHECK(std::filesystem::exists(dbPath));
    // The directory SQLite reports back is the same one, decoded the same way.
    REQUIRE(syncedPaths.size() == 1);
    CHECK(syncedPaths[0] == dir);
    // Nothing was created under another name beside it.
    std::vector<std::filesystem::path> created;
    for (const auto& entry : std::filesystem::directory_iterator{dir}) {
        if (entry.path().extension() == ".db") {
            created.push_back(entry.path().filename());
        }
    }
    CHECK(created == std::vector<std::filesystem::path>{dbPath.filename()});
    {
        morph::offline::SqliteOfflineQueue const reopened{morph::testing::storageOwner(), dbPath};
        auto const items = reopened.drain();
        REQUIRE(items.size() == 1);
        CHECK(items[0].id == itemId);
    }
    std::filesystem::remove_all(dir);
}

// ── Durability PRAGMAs ───────────────────────────────────────
//
// journal_mode=WAL, synchronous=FULL, and busy_timeout are all set at
// construction. journal_mode is a persistent property of the database file
// itself (unlike the other two, which are per-connection), so it is the one
// that can be read back from a fresh connection after the original closes;
// it is also the one construction verifies for itself, since a filesystem
// without shared-memory support silently falls back to `delete` mode
// instead of erroring.

TEST_CASE("morph::offline::SqliteOfflineQueue: journal_mode=WAL persists and is verified at construction",
          "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        (void)queue.enqueue("payload");
    }  // closed -- journal_mode lives in the file's own header, not the connection

    sqlite3* raw = nullptr;
    REQUIRE(sqlite3_open(dbPath.string().c_str(), &raw) == SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(raw, "PRAGMA journal_mode;", -1, &stmt, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    // sqlite3_column_text returns `const unsigned char*`; reading it as text
    // has no other spelling.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    std::string const mode{reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0))};
    CHECK(mode == "wal");
    sqlite3_finalize(stmt);
    sqlite3_close(raw);
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: a journal_mode that is not WAL warns and keeps working", "[sqlite]") {
    // An in-memory database always reports journal_mode "memory" regardless of
    // what is requested -- SQLite's own documented behavior (WAL needs shared
    // memory a `:memory:` database does not have), not a fault injected here.
    // It stands in for the real cases: NFS, CIFS/SMB, and some overlay/9p
    // mounts, which report "delete".
    //
    // The read-back must still happen -- that is what makes the fallback
    // visible instead of silent -- but it must not refuse the database. None of
    // these modes is less durable than WAL once `PRAGMA synchronous` is set
    // (SQLite's rollback-journal default is already FULL; it is WAL that lowers
    // it), and throwing here meant an app whose data directory sits on NFS
    // could not construct its queue at all.
    std::vector<std::string> warnings;
    morph::log::ScopedLoggerOverride const guard{[&warnings](morph::log::LogLevel level, std::string_view msg) {
        if (level == morph::log::LogLevel::warn) {
            warnings.emplace_back(msg);
        }
    }};

    std::optional<morph::offline::SqliteOfflineQueue> queue;
    REQUIRE_NOTHROW(queue.emplace(morph::testing::storageOwner(), std::filesystem::path{":memory:"}));

    CHECK(queue->journalMode() == "memory");
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].contains("journal_mode=WAL did not take"));
    CHECK(warnings[0].contains("memory"));

    // Load-bearing: the queue is not merely constructible, it works.
    auto const id = queue->enqueue("payload");
    CHECK(queue->drain().size() == 1);
    queue->markDone(id);
    CHECK(queue->drain().empty());
}

TEST_CASE("morph::offline::SqliteOfflineQueue: a WAL database reports journalMode() == \"wal\"", "[sqlite]") {
    // The other side of the case above: on an ordinary filesystem the read-back
    // must report `wal`, and must emit no warning. Without this, the warn path
    // above could pass while WAL silently never took anywhere.
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    std::vector<std::string> warnings;
    {
        morph::log::ScopedLoggerOverride const guard{[&warnings](morph::log::LogLevel level, std::string_view msg) {
            if (level == morph::log::LogLevel::warn) {
                warnings.emplace_back(msg);
            }
        }};
        morph::offline::SqliteOfflineQueue const queue{morph::testing::storageOwner(), dbPath};
        CHECK(queue.journalMode() == "wal");
    }
    CHECK(warnings.empty());
    removeDbFiles(dbPath);
}

TEST_CASE(
    "morph::offline::SqliteOfflineQueue: PRAGMA busy_timeout lets a write wait out a transient lock instead of "
    "failing immediately",
    "[sqlite]") {
    // The longest wait there is waits too. Mutation: pass its count to SQLite unclamped, which reads one past an `int`
    // as no wait.
    auto const busyTimeout = GENERATE(std::chrono::milliseconds{5'000}, std::chrono::milliseconds::max());
    CAPTURE(busyTimeout.count());
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    // The queue's owner is a thread of its own, so the enqueue below can block
    // in SQLite's busy handler there while this thread releases the lock. It
    // is built there too: built here, this thread would count as its owner
    // and the enqueue would run here, blocking the very thread that commits.
    morph::exec::ThreadPoolExecutor ownerThread{1};
    morph::exec::ThreadPoolExecutor repliesPool{1};
    morph::exec::OwnerStrand replies{repliesPool};  // serial: a completion's owner
    std::unique_ptr<morph::offline::SqliteOfflineQueue> built;
    std::atomic<bool> seeded{false};
    ownerThread.post([&] {
        built = std::make_unique<morph::offline::SqliteOfflineQueue>(
            ownerThread, dbPath, std::nullopt, ::morph::core::FileIoOps{},
            morph::offline::SqliteOfflineQueue::Synchronous::normal, busyTimeout);
        (void)built->enqueue("seed");  // ensure the WAL files exist before a second connection opens
        seeded = true;
    });
    REQUIRE(morph::testing::waitUntil([&] { return seeded.load(); }));
    auto& queue = *built;

    // A second, independent connection holding the write lock is the only
    // way SQLITE_BUSY becomes reachable from `queue`'s own connection at
    // all -- the queue's one owner already runs every statement *within*
    // this process one at a time, so nothing short of another connection
    // entirely can contend with it.
    //
    // Closed through a guard rather than a bare call at the end: every
    // assertion below is a Catch2 macro that throws on failure, and an early
    // unwind would otherwise leak the connection and leave the database locked
    // for whatever runs next.
    sqlite3* second = nullptr;
    REQUIRE(sqlite3_open(dbPath.string().c_str(), &second) == SQLITE_OK);
    auto closeSecond = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{second, &sqlite3_close};
    char* err = nullptr;
    REQUIRE(sqlite3_exec(second, "BEGIN IMMEDIATE;", nullptr, nullptr, &err) == SQLITE_OK);

    std::atomic<bool> enqueueSucceeded{false};
    std::atomic<bool> enqueueThrew{false};
    std::atomic<bool> writerEntered{false};
    // Asked from this thread, answered on the queue's owner, where it blocks
    // on the lock `second` holds.
    auto answer =
        std::make_shared<morph::async::Completion<uint64_t>>(queue.enqueue(replies, "blocked-until-lock-released"));
    replies.post([answer, &enqueueSucceeded, &enqueueThrew] {
        answer->then([&enqueueSucceeded](uint64_t) { enqueueSucceeded = true; });
        // What a zero/absent busy_timeout would produce instead.
        answer->onError([&enqueueThrew](const std::exception_ptr&) { enqueueThrew = true; });
    });
    writerEntered = true;

    // Wait for the writer to be inside enqueue() and blocked on the lock,
    // rather than sleeping a fixed 200ms and hoping. On a loaded runner the
    // fixed sleep could elapse before the writer reached sqlite3_step, so the
    // COMMIT released a lock nobody was waiting on and the test passed without
    // ever proving the busy handler ran.
    REQUIRE(morph::testing::waitUntil([&] { return writerEntered.load(); }));
    // `writerEntered` is published once the enqueue is asked for, so on its
    // own it proves only that -- not that the owner reached sqlite3_step and
    // found the lock held. Checking the two result flags right here would
    // therefore pass trivially, and keep passing with the busy_timeout PRAGMA
    // removed, which is the whole thing this test exists to pin.
    //
    // Requiring the call to still be *pending* after a bounded window is what
    // closes that: with no busy_timeout, sqlite3_step returns SQLITE_BUSY as
    // soon as it sees the lock, so `enqueueThrew` would flip well inside this
    // window and fail the assertion. The window is far below the 5s timeout
    // under test, so a correctly configured queue is still blocked when it
    // elapses.
    CHECK_FALSE(morph::testing::waitUntil([&] { return enqueueSucceeded.load() || enqueueThrew.load(); },
                                          morph::testing::WaitBudget{std::chrono::milliseconds{500}}));

    REQUIRE(sqlite3_exec(second, "COMMIT;", nullptr, nullptr, &err) == SQLITE_OK);
    REQUIRE(morph::testing::waitUntil([&] { return enqueueSucceeded.load() || enqueueThrew.load(); }));

    CHECK(enqueueSucceeded.load());
    CHECK_FALSE(enqueueThrew.load());
    // The database files can only be unlinked once both connections are closed:
    // Windows refuses to remove a file any process still holds open.
    closeSecond.reset();
    std::atomic<bool> released{false};
    ownerThread.post([&] {
        built.reset();
        released = true;
    });
    REQUIRE(morph::testing::waitUntil([&] { return released.load(); }));
    removeDbFiles(dbPath);
}

// ── Directory fsync ──────────────────────────────────────────
//
// `sqlite3_open()` creates `dbPath` (and, once journal_mode=WAL took, its
// "-wal"/"-shm" siblings) on first use -- a fresh directory entry that
// SQLite's own internal fsyncs of the *file's* contents never make durable.
// These confirm `FileIoOps::syncPath` is actually called once construction's
// schema setup succeeds, with the right directory, and that a failure there
// is surfaced rather than swallowed -- mirroring the equivalent
// `FileActionLog`/`FileOfflineQueue` tests in test_action_log_phase2.cpp /
// test_file_offline_queue.cpp.

TEST_CASE("morph::offline::SqliteOfflineQueue: construction syncs the containing directory after creating the file",
          "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    std::vector<std::filesystem::path> syncedPaths;
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [&syncedPaths](const std::filesystem::path& dir) {
        syncedPaths.push_back(dir);
        return 0;
    };

    // Scoped so the connection (and its -wal/-shm siblings) is closed before
    // removeDbFiles() unlinks them: Windows refuses to remove a file that is
    // still open.
    {
        morph::offline::SqliteOfflineQueue const queue{morph::testing::storageOwner(), dbPath, std::nullopt, ioOps};
    }

    REQUIRE(syncedPaths.size() == 1);
    CHECK(syncedPaths[0] == dbPath.parent_path());
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: an unsupported directory fsync warns instead of throwing", "[sqlite]") {
    // Same split as the file-backed queues: a directory fsync this platform or
    // mount cannot perform is a durability *ceiling*, not a failure, and must
    // not stop the database opening. A client that builds one of these from a
    // user-supplied path would otherwise be unable to start at all from a data
    // directory on NFS.
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);

    std::vector<std::string> warnings;
    morph::log::ScopedLoggerOverride const guard{[&warnings](morph::log::LogLevel level, std::string_view msg) {
        if (level == morph::log::LogLevel::warn) {
            warnings.emplace_back(msg);
        }
    }};

    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [](const std::filesystem::path&) { return EACCES; };

    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, std::nullopt, ioOps};
        auto const id = queue.enqueue("payload");
        CHECK(queue.drain().size() == 1);
        queue.markDone(id);
        CHECK(queue.drain().empty());
    }

    REQUIRE_FALSE(warnings.empty());
    CHECK(warnings[0].contains("cannot fsync the directory"));
    removeDbFiles(dbPath);
}

TEST_CASE("morph::offline::SqliteOfflineQueue: Synchronous selects the level SQLite actually applies", "[sqlite]") {
    // `full` is opt-in because it costs ~18x per mutation, and every mutation
    // here is its own commit -- so the parameter only earns its place if it
    // actually reaches SQLite. Asserted against the level read back from the
    // queue's own connection, not against the argument that was passed in.
    //
    // SQLite's numeric levels: 0 OFF, 1 NORMAL, 2 FULL, 3 EXTRA.
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);

    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(),
                                                 dbPath,
                                                 std::nullopt,
                                                 {},
                                                 morph::offline::SqliteOfflineQueue::Synchronous::full};
        CHECK(queue.synchronousLevel() == 2);
        // A working queue, not merely a constructible one.
        auto const id = queue.enqueue("durable-payload");
        CHECK(queue.drain().size() == 1);
        queue.markDone(id);
        CHECK(queue.drain().empty());
    }

    // The default, and the other side of the assertion: without it, a
    // read-back that always reported FULL would pass the check above.
    {
        morph::offline::SqliteOfflineQueue const queue{morph::testing::storageOwner(), dbPath};
        CHECK(queue.synchronousLevel() == 1);
    }

    removeDbFiles(dbPath);
}

TEST_CASE(
    "morph::offline::SqliteOfflineQueue: a failing directory fsync during construction throws and leaks no "
    "connection",
    "[sqlite]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [](const std::filesystem::path&) { return -1; };

    REQUIRE_THROWS_AS(morph::offline::SqliteOfflineQueue(morph::testing::storageOwner(), dbPath, std::nullopt, ioOps),
                      morph::offline::SqliteOfflineQueueError);

    // The failed construction must not have left the connection open -- a
    // fresh, real-I/O open of the same path must succeed cleanly.
    {
        morph::offline::SqliteOfflineQueue reopened{morph::testing::storageOwner(), dbPath};
        (void)reopened.enqueue("payload");
        REQUIRE(reopened.size() == 1);
    }
    removeDbFiles(dbPath);
}

// ── One owner ────────────────────────────────────────────────────────────────
//
// The connection belongs to the executor the queue was given: a write from a
// pool thread is posted there, and a read from another executor is answered
// there and delivered on the reader's. The owner probe reads the executor scope
// itself, so a statement run inline on the calling thread is recorded as off
// the owner.

TEST_CASE("morph::offline::SqliteOfflineQueue: writes from a pool thread and reads from the app run on the owner",
          "[sqlite][storage][owner]") {
    auto dbPath = tempDbPath();
    removeDbFiles(dbPath);
    {
        morph::exec::MainThreadExecutor owner;
        morph::exec::MainThreadExecutor app;
        morph::exec::ThreadPoolExecutor pool{1};
        // Built inside an owner task, so this thread is not the owner.
        std::unique_ptr<morph::offline::SqliteOfflineQueue> queue;
        owner.post([&] { queue = std::make_unique<morph::offline::SqliteOfflineQueue>(owner, dbPath); });
        owner.drain();
        REQUIRE(queue != nullptr);

        auto onPool = [&pool](auto work) {
            std::atomic<bool> done{false};
            pool.post([&] {
                work();
                done = true;
            });
            REQUIRE(morph::testing::waitUntil([&] { return done.load(); }));
        };
        // Attaches on `app`, runs the owner, then delivers on `app`.
        auto answerOn = [&owner, &app](auto completion, auto& value, bool& onApp) {
            app.post([&] {
                completion.then([&](const auto& settled) {
                    value = settled;
                    onApp = morph::exec::runningOn(app);
                });
            });
            owner.drain();
            app.drain();
        };

        morph::testing::OwnerProbeRecorder const recorder{owner.coreExecutor()};

        std::optional<uint64_t> itemId;
        bool enqueuedOnApp = false;
        answerOn(queue->enqueue(app, "payload", "key-1"), itemId, enqueuedOnApp);
        CHECK(recorder.allPosted("SqliteOfflineQueue::enqueue"));
        REQUIRE(itemId.has_value());
        CHECK(enqueuedOnApp);

        onPool([&] { queue->setAttempts(*itemId, 3); });
        owner.drain();
        CHECK(recorder.allPosted("SqliteOfflineQueue::setAttempts"));

        std::optional<std::vector<morph::offline::QueueItem>> drained;
        bool drainedOnApp = false;
        answerOn(queue->drain(app), drained, drainedOnApp);
        CHECK(recorder.allPosted("SqliteOfflineQueue::drain"));
        REQUIRE(drained.has_value());
        REQUIRE(drained->size() == 1U);
        CHECK(drained->front().attempts == 3U);
        CHECK(drainedOnApp);

        onPool([&] { queue->markDone(*itemId); });
        owner.drain();
        CHECK(recorder.allPosted("SqliteOfflineQueue::markDone"));

        std::optional<std::size_t> counted;
        bool countedOnApp = false;
        answerOn(queue->size(app), counted, countedOnApp);
        CHECK(recorder.allPosted("SqliteOfflineQueue::size"));
        CHECK(counted == std::size_t{0});
        CHECK(countedOnApp);
    }
    removeDbFiles(dbPath);
}

// ── A database file whose schema someone else created ──────────────────────
//
// `CREATE TABLE IF NOT EXISTS` leaves a table that is already there alone, so a
// file created by another writer can carry a looser column or a trigger of its
// own. These pre-create the table through a raw connection before the queue
// opens the file.

namespace {

void execRaw(const std::filesystem::path& dbPath, const char* sql) {
    sqlite3* raw = nullptr;
    REQUIRE(sqlite3_open(dbPath.string().c_str(), &raw) == SQLITE_OK);
    auto const closeRaw = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{raw, &sqlite3_close};
    char* err = nullptr;
    int const rc = sqlite3_exec(raw, sql, nullptr, nullptr, &err);
    std::string const message = err != nullptr ? err : "";
    sqlite3_free(err);
    INFO(message);
    REQUIRE(rc == SQLITE_OK);
}

}  // namespace

// Mutation: return the lookup's column (0) when the dedup SELECT finds no row, instead of throwing (the caller gets an
// id that names no row).
TEST_CASE(
    "morph::offline::SqliteOfflineQueue: a keyed enqueue that inserts nothing and finds no existing row throws "
    "rather than returning an id",
    "[sqlite]") {
    // A BEFORE INSERT trigger that RAISE(IGNORE)s skips the row without an
    // error: the INSERT reports no change, exactly as a dedup hit does, but no
    // row holds the key -- the state a second writer deleting the existing row
    // between the INSERT and the lookup leaves behind.
    auto const dbPath = tempDbPath();
    removeDbFiles(dbPath);
    execRaw(dbPath,
            "CREATE TABLE morph_offline_queue ("
            "  id              INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  payload         TEXT    NOT NULL,"
            "  idempotency_key TEXT    NOT NULL DEFAULT '',"
            "  attempts        INTEGER NOT NULL DEFAULT 0,"
            "  enqueued_at     INTEGER NOT NULL);"
            "CREATE TRIGGER swallow_ghost BEFORE INSERT ON morph_offline_queue "
            "WHEN NEW.idempotency_key = 'ghost' BEGIN SELECT RAISE(IGNORE); END;");
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        REQUIRE_THROWS_WITH(queue.enqueue("payload", "ghost"),
                            Catch::Matchers::ContainsSubstring("could not resolve the existing id"));
        CHECK(queue.size() == 0U);
        // Any other key still inserts.
        auto const id = queue.enqueue("payload", "real");
        auto const items = queue.drain();
        REQUIRE(items.size() == 1U);
        CHECK(items[0].id == id);
    }
    removeDbFiles(dbPath);
}

// Mutation: have textColumn's NULL arm return anything but an empty string (the legacy row drains with a key it
// never had).
TEST_CASE("morph::offline::SqliteOfflineQueue: a NULL idempotency key in a pre-existing row drains as empty",
          "[sqlite]") {
    auto const dbPath = tempDbPath();
    removeDbFiles(dbPath);
    execRaw(dbPath,
            "CREATE TABLE morph_offline_queue ("
            "  id              INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  payload         TEXT    NOT NULL,"
            "  idempotency_key TEXT,"
            "  attempts        INTEGER NOT NULL DEFAULT 0,"
            "  enqueued_at     INTEGER NOT NULL);"
            "INSERT INTO morph_offline_queue (payload, idempotency_key, attempts, enqueued_at) "
            "VALUES ('legacy', NULL, 1, 0);");
    {
        morph::offline::SqliteOfflineQueue const queue{morph::testing::storageOwner(), dbPath};
        auto const items = queue.drain();
        REQUIRE(items.size() == 1U);
        CHECK(items[0].payload == "legacy");
        CHECK(items[0].idempotencyKey.empty());
        CHECK(items[0].attempts == 1U);
    }
    removeDbFiles(dbPath);
}

// ── Statements compiled once, the depth counted once ────────────────────────
//
// Both are counted inside SQLite, through its public hooks: an authorizer is asked once about each statement it
// compiles, and a statement trace reports each one it runs.

namespace {

struct SqliteCounts {
    std::map<std::string, int> compiled;  // per kind of access to the queue's table
    int countsRun{0};
};

SqliteCounts& sqliteCounts() {
    static SqliteCounts counts;
    return counts;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): SQLite's own callback signatures.
int noteCompile(void* /*context*/, int action, const char* table, const char* /*column*/, const char* /*database*/,
                const char* /*trigger*/) {
    bool const queueTable = table != nullptr && std::string_view{table} == "morph_offline_queue";
    if (action == SQLITE_INSERT && queueTable) {
        ++sqliteCounts().compiled["insert"];
    } else if (action == SQLITE_DELETE && queueTable) {
        ++sqliteCounts().compiled["delete"];
    } else if (action == SQLITE_SELECT) {
        ++sqliteCounts().compiled["select"];
    }
    return SQLITE_OK;
}

int noteRun(unsigned /*kind*/, void* /*context*/, void* statement, void* /*text*/) {
    std::string_view const sql{sqlite3_sql(static_cast<sqlite3_stmt*>(statement))};
    if (sql.contains("COUNT(*)")) {
        ++sqliteCounts().countsRun;
    }
    return 0;
}

int watchConnection(sqlite3* database, char** /*error*/, const void* /*api*/) {
    static_cast<void>(sqlite3_set_authorizer(database, &noteCompile, nullptr));
    static_cast<void>(sqlite3_trace_v2(database, SQLITE_TRACE_STMT, &noteRun, nullptr));
    return SQLITE_OK;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

/// Counts on every connection opened while it is alive.
class CountingConnections {
public:
    CountingConnections() {
        sqliteCounts() = {};
        REQUIRE(sqlite3_auto_extension(entry()) == SQLITE_OK);
    }
    ~CountingConnections() { static_cast<void>(sqlite3_cancel_auto_extension(entry())); }
    CountingConnections(const CountingConnections&) = delete;
    CountingConnections& operator=(const CountingConnections&) = delete;
    CountingConnections(CountingConnections&&) = delete;
    CountingConnections& operator=(CountingConnections&&) = delete;

private:
    // SQLite takes the entry point as `void (*)(void)` and calls it with the signature above.
    // NOLINTNEXTLINE(bugprone-bitwise-pointer-cast): -Wcast-function-type-strict refuses the reinterpret_cast.
    static void (*entry())() { return std::bit_cast<void (*)()>(&watchConnection); }
};

}  // namespace

// Mutation: prepare and finalize inside each operation.
TEST_CASE("morph::offline::SqliteOfflineQueue: each statement is compiled once for the queue's lifetime",
          "[sqlite][statements]") {
    auto const dbPath = tempDbPath();
    {
        CountingConnections const counting;
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        sqliteCounts().compiled.clear();
        for (int round = 0; round < 20; ++round) {
            auto const plain = queue.enqueue("plain");
            auto const keyed = queue.enqueue("keyed", "key");
            CHECK(queue.enqueue("keyed again", "key") == keyed);
            CHECK(queue.drain().size() == 2);
            CHECK(queue.size() == 2);
            queue.markDone(plain);
            queue.markDone(keyed);
        }
        CHECK(sqliteCounts().compiled["insert"] == 2);  // with a key and without
        CHECK(sqliteCounts().compiled["delete"] == 1);
        CHECK(sqliteCounts().compiled["select"] == 3);  // drain, size, the lookup of a duplicate's id
    }
    removeDbFiles(dbPath);
}

// Mutation: count the rows in every capacity check.
TEST_CASE("morph::offline::SqliteOfflineQueue: a bounded queue counts its rows once while it is the only writer",
          "[sqlite][overflow]") {
    auto const dbPath = tempDbPath();
    {
        CountingConnections const counting;
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, std::size_t{10}};
        std::vector<std::uint64_t> ids;
        for (int round = 0; round < 20; ++round) {
            while (ids.size() < 10) {
                ids.push_back(queue.enqueue("item"));
            }
            CHECK_THROWS_AS(queue.enqueue("over the cap"), morph::offline::OfflineQueueFullError);
            queue.markDone(ids.back());
            queue.markDone(ids.back());  // a second time: no row, so no room gained
            ids.pop_back();
        }
        CHECK(sqliteCounts().countsRun == 1);
    }
    {
        // An unbounded queue has nothing to check, so it never counts.
        CountingConnections const counting;
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        (void)queue.enqueue("item");
        CHECK(sqliteCounts().countsRun == 0);
    }
    removeDbFiles(dbPath);
}

// Mutation: skip the data_version check in depth() (the first queue then judges by its own writes alone).
TEST_CASE("morph::offline::SqliteOfflineQueue: the cap holds over rows another connection adds and removes",
          "[sqlite][overflow]") {
    auto const dbPath = tempDbPath();
    {
        constexpr std::size_t kCap = 5;
        morph::offline::SqliteOfflineQueue first{morph::testing::storageOwner(), dbPath, kCap};
        morph::offline::SqliteOfflineQueue second{morph::testing::storageOwner(), dbPath, kCap};
        std::vector<std::uint64_t> ids;
        // Both write in turn, in runs of different lengths, so each is the stale one in every combination. `ids` is
        // the truth both are held to.
        for (unsigned step = 0; step < 300; ++step) {
            INFO("step " << step);
            auto& queue = (step / 3) % 2 == 0 ? first : second;
            if (step % 7 < 4) {
                if (ids.size() < kCap) {
                    ids.push_back(queue.enqueue("item"));
                } else {
                    CHECK_THROWS_AS(queue.enqueue("over the cap"), morph::offline::OfflineQueueFullError);
                }
            } else if (!ids.empty()) {
                queue.markDone(ids.front());
                ids.erase(ids.begin());
            }
            REQUIRE(queue.size() == ids.size());
        }
    }
    removeDbFiles(dbPath);
}

// Mutation: count an enqueue that inserted nothing as one row more.
TEST_CASE("morph::offline::SqliteOfflineQueue: a deduplicated or failed enqueue takes no room under the cap",
          "[sqlite][overflow]") {
    auto const dbPath = tempDbPath();
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(),
                                                 dbPath,
                                                 std::size_t{3},
                                                 {},
                                                 morph::offline::SqliteOfflineQueue::Synchronous::normal,
                                                 std::chrono::milliseconds{0}};
        auto const keyed = queue.enqueue("keyed", "key");
        CHECK(queue.enqueue("keyed", "key") == keyed);
        auto const second = queue.enqueue("second");
        auto const third = queue.enqueue("third");  // the third place is still free
        CHECK_THROWS_AS(queue.enqueue("fourth"), morph::offline::OfflineQueueFullError);
        queue.markDone(second);
        queue.markDone(third);

        sqlite3* blocker = nullptr;
        REQUIRE(sqlite3_open(dbPath.string().c_str(), &blocker) == SQLITE_OK);
        REQUIRE(sqlite3_exec(blocker, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
        CHECK_THROWS_AS(queue.enqueue("blocked"), morph::offline::SqliteOfflineQueueError);
        CHECK_THROWS_AS(queue.markDone(keyed), morph::offline::SqliteOfflineQueueError);
        REQUIRE(sqlite3_exec(blocker, "ROLLBACK;", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(blocker);

        // The statement that failed works again, and there is room for exactly two more.
        (void)queue.enqueue("second");
        (void)queue.enqueue("third");
        CHECK_THROWS_AS(queue.enqueue("fourth"), morph::offline::OfflineQueueFullError);
        CHECK(queue.size() == 3);
    }
    removeDbFiles(dbPath);
}

// Mutation: leave out the reset in ~StatementRun (a SELECT left on its row holds a read transaction, and the
// checkpoint reports busy).
TEST_CASE("morph::offline::SqliteOfflineQueue: no operation leaves a read transaction open", "[sqlite][statements]") {
    auto const dbPath = tempDbPath();
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath, std::size_t{100}};
        REQUIRE(queue.journalMode() == "wal");
        (void)queue.enqueue("payload", "key");
        (void)queue.enqueue("payload", "key");  // looks the existing row up
        CHECK(queue.size() == 1);
        CHECK(queue.drain().size() == 1);

        sqlite3* other = nullptr;
        REQUIRE(sqlite3_open(dbPath.string().c_str(), &other) == SQLITE_OK);
        sqlite3_stmt* checkpoint = nullptr;
        REQUIRE(sqlite3_prepare_v2(other, "PRAGMA wal_checkpoint(TRUNCATE);", -1, &checkpoint, nullptr) == SQLITE_OK);
        REQUIRE(sqlite3_step(checkpoint) == SQLITE_ROW);
        CHECK(sqlite3_column_int(checkpoint, 0) == 0);  // 1 when a reader or a writer held it up
        CHECK(sqlite3_finalize(checkpoint) == SQLITE_OK);
        sqlite3_close(other);
    }
    removeDbFiles(dbPath);
}

// Mutation: close with sqlite3_close, which refuses while the cached statements exist and leaves the connection open.
TEST_CASE("morph::offline::SqliteOfflineQueue: destroying the queue closes its connection", "[sqlite][statements]") {
    auto const dbPath = tempDbPath();
    {
        morph::offline::SqliteOfflineQueue queue{morph::testing::storageOwner(), dbPath};
        (void)queue.enqueue("payload");
        (void)queue.drain();
        REQUIRE(std::filesystem::exists(dbPath.string() + "-wal"));
    }
    // The last connection to close removes the write-ahead log.
    CHECK_FALSE(std::filesystem::exists(dbPath.string() + "-wal"));
    removeDbFiles(dbPath);
}
