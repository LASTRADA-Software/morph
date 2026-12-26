// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/observability.hpp>
#include <morph/core/owner_strand.hpp>
#include <morph/offline/offline_queue.hpp>
#include <morph/offline/sync_worker.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "test_support.hpp"

TEST_CASE("morph::offline::SyncWorker: run on empty queue returns zero successful and zero failed", "[sync]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return true; }};
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    REQUIRE(result.successful == 0);
    REQUIRE(result.failed == 0);
}

TEST_CASE("morph::offline::SyncWorker: successful replay removes items from queue", "[sync]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("item1");
    (void)queue.enqueue("item2");

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return true; }};
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    REQUIRE(result.successful == 2);
    REQUIRE(result.failed == 0);
    REQUIRE(queue.drain().empty());
}

TEST_CASE("morph::offline::SyncWorker: failed replay leaves items in queue", "[sync]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("item1");
    (void)queue.enqueue("item2");

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return false; }};
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    REQUIRE(result.successful == 0);
    REQUIRE(result.failed == 2);
    REQUIRE(queue.drain().size() == 2);
}

TEST_CASE("morph::offline::SyncWorker: partial replay  -  first succeeds, second fails", "[sync]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("good");
    (void)queue.enqueue("bad");

    int call = 0;
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [&](const std::string&) {
                                          return ++call == 1;  // first call succeeds, second fails
                                      }};
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    REQUIRE(result.successful == 1);
    REQUIRE(result.failed == 1);
    auto remaining = queue.drain();
    REQUIRE(remaining.size() == 1);
    REQUIRE(remaining[0].payload == "bad");
}

TEST_CASE("morph::offline::SyncWorker: replay function receives the correct payload", "[sync]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("hello");
    (void)queue.enqueue("world");

    std::vector<std::string> received;
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [&](const std::string& payload) {
                                          received.push_back(payload);
                                          return true;
                                      }};
    morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    REQUIRE(received.size() == 2);
    REQUIRE(received[0] == "hello");
    REQUIRE(received[1] == "world");
}

TEST_CASE("morph::offline::SyncWorker: stop() aborts run() before processing items", "[sync][stop]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    for (int i = 0; i < 10; ++i) {
        (void)queue.enqueue("item" + std::to_string(i));
    }

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return true; }};

    // Signal stop before calling run().
    worker.stop();
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    // stop was set, so run() sees _stopped immediately and processes zero items.
    REQUIRE(result.successful == 0);
    REQUIRE(queue.drain().size() == 10);
}

TEST_CASE("morph::offline::SyncWorker: replay exception is caught  -  item stays in queue, run continues",
          "[sync][exception]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("throws");
    (void)queue.enqueue("ok");

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string& payload) -> bool {
                                          if (payload == "throws") {
                                              throw std::runtime_error("boom");
                                          }
                                          return true;
                                      }};
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    REQUIRE(result.successful == 1);
    REQUIRE(result.failed == 1);
    // "throws" item remains; "ok" item was removed.
    auto remaining = queue.drain();
    REQUIRE(remaining.size() == 1);
    REQUIRE(remaining[0].payload == "throws");
}

// ── run()'s completion settles whichever queue verb throws ──────────────────
//
// The replay function and the dead-letter sink are guarded; the queue's own
// verbs are host code too, and the shipped file and SQLite queues throw from
// them on a failed write. Whichever one throws, and whether run() drains at
// once (called on the owner) or posts the drain, the caller's completion must
// settle, carrying the exception, rather than never firing.

namespace {
enum class ThrowingVerb : std::uint8_t { drain, markDoneOnSuccess, setAttemptsOnReject, markDoneOnDeadLetter };

struct ThrowingQueue : morph::offline::IOfflineQueue {
    explicit ThrowingQueue(ThrowingVerb throwingVerb) : verb{throwingVerb} {}
    uint64_t enqueue(std::string payload) override {
        items.push_back(
            morph::offline::QueueItem{.id = ++nextId, .payload = std::move(payload), .idempotencyKey = {}});
        return nextId;
    }
    [[nodiscard]] std::vector<morph::offline::QueueItem> drain() const override {
        if (verb == ThrowingVerb::drain) {
            throw std::runtime_error("disk full");
        }
        return items;
    }
    void markDone(uint64_t) override {
        if (verb == ThrowingVerb::markDoneOnSuccess || verb == ThrowingVerb::markDoneOnDeadLetter) {
            throw std::runtime_error("disk full");
        }
    }
    void setAttempts(uint64_t, morph::offline::Attempts) override {
        if (verb == ThrowingVerb::setAttemptsOnReject) {
            throw std::runtime_error("disk full");
        }
    }
    ThrowingVerb verb;
    std::vector<morph::offline::QueueItem> items;
    uint64_t nextId{0};
};

const char* nameOf(ThrowingVerb verb) {
    switch (verb) {
        case ThrowingVerb::drain:
            return "drain";
        case ThrowingVerb::markDoneOnSuccess:
            return "markDone after a successful replay";
        case ThrowingVerb::setAttemptsOnReject:
            return "setAttempts after a rejected replay";
        case ThrowingVerb::markDoneOnDeadLetter:
            return "markDone after the last attempt";
        default:
            return "?";
    }
}
}  // namespace

TEST_CASE("morph::offline::SyncWorker: a throwing queue verb settles run()'s completion with the exception",
          "[sync][exception]") {
    morph::log::ScopedLoggerOverride const quiet{[](morph::log::LogLevel, std::string_view) {}};
    for (auto const verb : {ThrowingVerb::drain, ThrowingVerb::markDoneOnSuccess, ThrowingVerb::setAttemptsOnReject,
                            ThrowingVerb::markDoneOnDeadLetter}) {
        // Called from a task of the worker's owner, run() drains at once;
        // called from outside it, run() posts the drain.
        for (bool const onOwner : {true, false}) {
            INFO(nameOf(verb) << " throws; run() called " << (onOwner ? "on" : "off") << " the owner");
            ThrowingQueue queue{verb};
            (void)queue.enqueue("item");
            if (verb == ThrowingVerb::markDoneOnDeadLetter) {
                queue.items.front().attempts = 4;  // this rejection is the last one the budget allows
            }
            bool const replaySucceeds = verb == ThrowingVerb::markDoneOnSuccess;
            morph::exec::IExecutor& owner = onOwner
                                                ? static_cast<morph::exec::IExecutor&>(morph::testing::storageOwner())
                                                : morph::testing::inlineOwner();
            morph::offline::SyncWorker worker{owner, queue,
                                              [replaySucceeds](const std::string&) { return replaySucceeds; }};
            morph::exec::MainThreadExecutor app;
            std::optional<morph::async::Completion<morph::offline::SyncResult>> completion;
            std::string runThrew;
            auto const callRun = [&] {
                try {
                    completion.emplace(worker.run(app));
                } catch (const std::exception& error) {
                    runThrew = error.what();
                }
            };
            if (onOwner) {
                morph::testing::storageOwner().post(callRun);
                morph::testing::storageOwner().drain();
            } else {
                callRun();
            }
            CHECK(runThrew.empty());
            CHECK(completion.has_value());
            if (!completion) {
                continue;
            }
            std::string outcome = "settled with a result";
            try {
                (void)morph::testing::awaitValueOn(app, std::move(*completion), std::chrono::seconds{2});
            } catch (const std::exception& error) {
                outcome = error.what();
            }
            CHECK(outcome == "disk full");
        }
    }
}

TEST_CASE("morph::offline::SyncWorker: concurrent run() calls are serialised  -  second waits for first",
          "[sync][threading]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    for (int i = 0; i < 4; ++i) {
        (void)queue.enqueue("item" + std::to_string(i));
    }

    std::atomic<int> replayCount{0};
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [&](const std::string&) {
                                          ++replayCount;
                                          std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                          return true;
                                      }};

    morph::offline::SyncResult result1;
    morph::offline::SyncResult result2;
    std::thread thr1{[&] {
        result1 = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }};
    std::thread thr2{[&] {
        result2 = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }};
    thr1.join();
    thr2.join();

    // One run drains all 4 items; the other finds the queue empty.
    REQUIRE(result1.successful + result2.successful == 4);
    REQUIRE(queue.drain().empty());
}

TEST_CASE("morph::offline::SyncWorker: stop resets after run  -  next run proceeds normally", "[sync][stop]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("a");
    (void)queue.enqueue("b");

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return true; }};

    // First run is aborted immediately (stop before run).
    worker.stop();
    morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    // Items remain because run() was aborted.
    // (If by chance 0 items were enqueued, re-enqueue to guarantee the next run has work.)
    if (queue.drain().empty()) {
        (void)queue.enqueue("c");
    }

    // Second run must not inherit the stop flag  -  processes all remaining items.
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    REQUIRE(result.successful > 0);
    REQUIRE(queue.drain().empty());
}

// ── Coverage: durable attempts + DeadLetterSink (see docs/spec/offline/offline.md,
// "Retry counter is in-memory unless the queue opts into persisting it" and
// "Dead-lettering has an optional recovery hook") ───────────────────────────

TEST_CASE("morph::offline::SyncWorker: no DeadLetterSink set  -  default log-and-drop path fires unchanged",
          "[sync][attempts][logger]") {
    std::vector<std::string> logged;  // declared first: it must outlive the guard's sink
    morph::log::ScopedLoggerOverride const guard{
        [&](morph::log::LogLevel, std::string_view msg) { logged.emplace_back(msg); }};

    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("poison-payload");
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return false; }};

    morph::offline::SyncResult result;
    for (int i = 0; i < 5; ++i) {
        result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }
    REQUIRE(result.deadLettered == 1);

    bool foundDropLine = false;
    for (const auto& line : logged) {
        if (line.contains("dead-lettered after 5 failed attempts")) {
            foundDropLine = true;
        }
    }
    REQUIRE(foundDropLine);
}

// Mutation: log the item's payload in either dead-letter line, or leave out its id or size.
TEST_CASE("morph::offline::SyncWorker: a dead-lettered item's log line names its id and size, never its payload",
          "[sync][attempts][logger]") {
    // The payload a user wrote offline, and its key; neither may reach a log line, whatever dead-letters it.
    std::string const secret = "iban=DE00SECRET-MARKER";
    bool const sinkThrows = GENERATE(false, true);
    struct Line {
        morph::log::LogLevel level{};
        std::string text;
    };
    std::vector<Line> logged;  // declared first: it must outlive the guard's sink
    morph::log::ScopedLoggerOverride const guard{[&](morph::log::LogLevel level, std::string_view msg) {
        logged.push_back({.level = level, .text = std::string{msg}});
    }};

    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("first");
    auto const id = queue.enqueue(secret, "idem-KEY-MARKER");
    morph::offline::SyncWorker::DeadLetterSink sink;
    if (sinkThrows) {
        // A sink may quote the payload in its exception, so that text is not logged either.
        sink = [](const morph::offline::QueueItem& poisoned) -> void {
            throw std::runtime_error("sink boom: " + poisoned.payload);
        };
    }
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                      [](const std::string& payload) { return payload == "first"; }, std::move(sink)};

    morph::offline::SyncResult result;
    for (int i = 0; i < 5; ++i) {
        result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }
    REQUIRE(result.deadLettered == 1);
    REQUIRE(queue.drain().empty());

    std::string const expectedId = "item " + std::to_string(id);
    std::string const expectedSize = std::to_string(secret.size()) + " bytes";
    std::size_t deadLetterLines = 0;
    for (const auto& line : logged) {
        CHECK(!line.text.contains("SECRET-MARKER"));
        CHECK(!line.text.contains("KEY-MARKER"));
        if (line.text.contains("dead-letter")) {
            ++deadLetterLines;
            CHECK(line.level == morph::log::LogLevel::error);
            CHECK(line.text.contains(expectedId));
            CHECK(line.text.contains(expectedSize));
        }
    }
    CHECK(deadLetterLines == 1);
}

TEST_CASE(
    "morph::offline::SyncWorker: DeadLetterSink set  -  receives the exhausted item before removal and suppresses "
    "the default log line",
    "[sync][attempts]") {
    std::vector<std::string> logged;  // declared first: it must outlive the guard's sink
    morph::log::ScopedLoggerOverride const guard{
        [&](morph::log::LogLevel, std::string_view msg) { logged.emplace_back(msg); }};

    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    auto id = queue.enqueue("poison-payload", "idem-key-1");

    std::vector<morph::offline::QueueItem> sunk;
    std::size_t queueSizeDuringSink = 0;
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return false; },
                                      [&](const morph::offline::QueueItem& poisoned) {
                                          // The sink must run before markDone: capture the queue
                                          // size mid-callback (asserted after run() returns -- a
                                          // failed REQUIRE here would be swallowed by run()'s own
                                          // try/catch around the sink call).
                                          queueSizeDuringSink = queue.drain().size();
                                          sunk.push_back(poisoned);
                                      }};

    morph::offline::SyncResult result;
    for (int i = 0; i < 5; ++i) {
        result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }

    REQUIRE(result.deadLettered == 1);
    REQUIRE(queueSizeDuringSink == 1);
    REQUIRE(sunk.size() == 1);
    REQUIRE(sunk[0].id == id);
    REQUIRE(sunk[0].payload == "poison-payload");
    REQUIRE(sunk[0].idempotencyKey == "idem-key-1");
    REQUIRE(sunk[0].attempts == 5);
    REQUIRE(queue.drain().empty());

    for (const auto& line : logged) {
        REQUIRE(!line.contains("dead-lettered after 5 failed attempts"));
    }
}

TEST_CASE("morph::offline::SyncWorker: a throwing DeadLetterSink is caught  -  item is still removed",
          "[sync][attempts][exception]") {
    std::vector<std::string> logged;  // declared first: it must outlive the guard's sink
    morph::log::ScopedLoggerOverride const guard{
        [&](morph::log::LogLevel, std::string_view msg) { logged.emplace_back(msg); }};

    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("poison");

    morph::offline::SyncWorker worker{
        morph::testing::inlineOwner(), queue, [](const std::string&) { return false; },
        [](const morph::offline::QueueItem&) -> void { throw std::runtime_error("sink boom"); }};

    morph::offline::SyncResult result;
    for (int i = 0; i < 5; ++i) {
        result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }

    REQUIRE(result.deadLettered == 1);
    REQUIRE(queue.drain().empty());

    bool foundThrowLine = false;
    for (const auto& line : logged) {
        if (line.find("dead-letter sink threw") != std::string::npos) {
            foundThrowLine = true;
        }
    }
    REQUIRE(foundThrowLine);
}

TEST_CASE(
    "morph::offline::SyncWorker: a queue that persists attempts dead-letters cumulatively across a simulated "
    "restart",
    "[sync][attempts][durable]") {
    // Silence the dead-letter error log.
    morph::log::ScopedLoggerOverride const guard{[](morph::log::LogLevel, std::string_view) {}};

    morph::offline::InMemoryOfflineQueue queue{
        morph::testing::inlineOwner()};  // overrides setAttempts -> persists across "restarts"
    (void)queue.enqueue("poison");

    morph::offline::SyncResult result;
    for (int i = 0; i < 5; ++i) {
        // A fresh SyncWorker each iteration simulates a process restart: its
        // in-memory _attempts map starts empty every time, so only the count
        // persisted on the queue's QueueItem::attempts carries over.
        morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                          [](const std::string&) { return false; }};
        result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }

    REQUIRE(result.deadLettered == 1);
    REQUIRE(queue.drain().empty());
}

namespace {
/// IOfflineQueue that does NOT override setAttempts, so QueueItem::attempts
/// never advances -- used to prove SyncWorker falls back to a purely
/// in-memory count (today's original behavior) when the queue does not
/// persist attempts.
struct NonDurableQueue : morph::offline::IOfflineQueue {
    uint64_t enqueue(std::string payload) override {
        uint64_t const itemId = ++nextId;
        items.push_back(morph::offline::QueueItem{.id = itemId, .payload = std::move(payload), .idempotencyKey = {}});
        return itemId;
    }
    std::vector<morph::offline::QueueItem> drain() const override { return items; }
    void markDone(uint64_t itemId) override {
        std::erase_if(items, [itemId](const morph::offline::QueueItem& item) { return item.id == itemId; });
    }
    // setAttempts intentionally NOT overridden: inherits IOfflineQueue's no-op.

    std::vector<morph::offline::QueueItem> items;
    uint64_t nextId{0};
};
}  // namespace

TEST_CASE(
    "morph::offline::SyncWorker: a queue that does not override setAttempts resets the count on a new SyncWorker",
    "[sync][attempts]") {
    NonDurableQueue queue;
    (void)queue.enqueue("poison");

    {
        morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                          [](const std::string&) { return false; }};
        // 4 failures with the SAME worker instance: not exhausted yet (cap is 5).
        for (int i = 0; i < 4; ++i) {
            auto result =
                morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
            REQUIRE(result.failed == 1);
        }
    }

    // "Restart": a fresh SyncWorker over the same (non-persisting) queue. Its
    // in-memory count starts at 0, and QueueItem::attempts was never written
    // back (setAttempts is the inherited no-op), so this failure is attempt
    // #1, not #5 -- today's in-memory-only behavior, unchanged.
    morph::offline::SyncWorker worker2{morph::testing::inlineOwner(), queue, [](const std::string&) { return false; }};
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker2.run(reply); });
    REQUIRE(result.failed == 1);
    REQUIRE(result.deadLettered == 0);
    REQUIRE(queue.drain().size() == 1);
}

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::offline::SyncWorker: run() emits queueDepth with the pending count at drain",
          "[sync][observability]") {
    morph::observe::ScopedObserveOverride guard;
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("item1");
    (void)queue.enqueue("item2");
    (void)queue.enqueue("item3");

    std::vector<double> samples;
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent& evt) {
        if (evt.metric == morph::observe::Metric::queueDepth) {
            samples.push_back(evt.value);
        }
    });

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return true; }};
    morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    REQUIRE(samples.size() == 1);
    REQUIRE(samples[0] == 3.0);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

TEST_CASE("morph::offline::SyncWorker: run() over a queue at maxDepth still drains and replays normally",
          "[sync][overflow]") {
    // maxDepth bounds enqueue(); it has no bearing on drain()/replay -- a
    // full queue still drains and replays every pending item exactly as an
    // unbounded one would.
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner(), 3};
    (void)queue.enqueue("a");
    (void)queue.enqueue("b");
    (void)queue.enqueue("c");
    REQUIRE_THROWS_AS(queue.enqueue("d"), morph::offline::OfflineQueueFullError);

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return true; }};
    auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });

    REQUIRE(result.successful == 3);
    REQUIRE(result.failed == 0);
    REQUIRE(queue.drain().empty());

    // Capacity freed up by the successful replay -- enqueue succeeds again.
    REQUIRE_NOTHROW(queue.enqueue("e"));
}

// ── An undelivered replay must not spend the retry budget ──────────────────
//
// `ReplayFunction` returns `bool`, whose only two outcomes are "remove it" and
// "charge one attempt". That gives the caller no way to say *"this never
// reached the server"*, so a transport failure and a server-side rejection are
// charged to the same 5-attempt budget -- and that budget is durable. Five
// reconnect flaps therefore dead-letter every queued item, reporting work the
// server never saw as work that could not be applied, and dropping the payload
// unless the host's sink persisted it.
//
// `ReplayOutcome` adds the missing third outcome. `Undelivered` leaves the
// item queued and charges nothing; `Rejected` behaves exactly as `false` did.

namespace {
/// Records every `setAttempts` write so a test can prove the *durable* count
/// is left alone, not merely the in-memory one.
struct AttemptRecordingQueue : morph::offline::InMemoryOfflineQueue {
    using morph::offline::InMemoryOfflineQueue::InMemoryOfflineQueue;
    void setAttempts(uint64_t itemId, morph::offline::Attempts attempts) override {
        writes.emplace_back(itemId, attempts.value());
        morph::offline::InMemoryOfflineQueue::setAttempts(itemId, attempts);
    }
    std::vector<std::pair<uint64_t, uint32_t>> writes;
};
}  // namespace

TEST_CASE("morph::offline::SyncWorker: an Undelivered replay never exhausts the retry budget", "[sync][issue343]") {
    // The finding's own reproduction: five reconnect flaps, each replaying
    // into a connection that drops before the server commits anything.
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("card-move-0");
    (void)queue.enqueue("card-move-1");
    (void)queue.enqueue("card-move-2");

    std::vector<morph::offline::QueueItem> dead;
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                      [](const std::string&) { return morph::offline::ReplayOutcome::Undelivered; },
                                      [&dead](const morph::offline::QueueItem& item) { dead.push_back(item); }};

    for (int flap = 0; flap < 5; ++flap) {
        auto result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
        CHECK(result.successful == 0);
        CHECK(result.failed == 0);
        CHECK(result.undelivered == 3);
        CHECK(result.deadLettered == 0);
    }

    CHECK(dead.empty());
    REQUIRE(queue.size() == 3);

    // ...and the work is still replayable once the connection is genuinely back.
    morph::offline::SyncWorker good{morph::testing::inlineOwner(), queue,
                                    [](const std::string&) { return morph::offline::ReplayOutcome::Succeeded; }};
    auto const final = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return good.run(reply); });
    CHECK(final.successful == 3);
    REQUIRE(queue.drain().empty());
}

TEST_CASE("morph::offline::SyncWorker: an Undelivered replay does not advance the durable attempt count",
          "[sync][issue343][attempts]") {
    // The budget survives process restarts via setAttempts(), so "charges no
    // attempt" has to mean the durable count too -- not just the in-memory map.
    AttemptRecordingQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("payload");

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                      [](const std::string&) { return morph::offline::ReplayOutcome::Undelivered; }};
    for (int i = 0; i < 5; ++i) {
        (void)morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }

    CHECK(queue.writes.empty());
    auto const items = queue.drain();
    REQUIRE(items.size() == 1);
    REQUIRE(items.front().attempts == 0);
}

TEST_CASE("morph::offline::SyncWorker: a Rejected replay spends the budget exactly as `false` always did",
          "[sync][issue343]") {
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("refused");

    std::vector<morph::offline::QueueItem> dead;
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                      [](const std::string&) { return morph::offline::ReplayOutcome::Rejected; },
                                      [&dead](const morph::offline::QueueItem& item) { dead.push_back(item); }};

    for (int i = 0; i < 4; ++i) {
        auto const result =
            morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
        CHECK(result.failed == 1);
        CHECK(result.undelivered == 0);
        CHECK(result.deadLettered == 0);
    }
    auto const fifth = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    CHECK(fifth.deadLettered == 1);
    REQUIRE(dead.size() == 1);
    CHECK(dead.front().attempts == 5);
    REQUIRE(queue.drain().empty());
}

TEST_CASE("morph::offline::SyncWorker: undelivered flaps between rejections do not shorten the budget",
          "[sync][issue343]") {
    // The distinction has to hold when the two interleave, which is the real
    // shape of a flaky link: a genuine refusal still costs one attempt, and no
    // number of undelivered attempts in between brings the cap any closer.
    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("payload");

    bool deliver = false;
    std::vector<morph::offline::QueueItem> dead;
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                      [&deliver](const std::string&) {
                                          return deliver ? morph::offline::ReplayOutcome::Rejected
                                                         : morph::offline::ReplayOutcome::Undelivered;
                                      },
                                      [&dead](const morph::offline::QueueItem& item) { dead.push_back(item); }};

    for (int rejection = 0; rejection < 4; ++rejection) {
        deliver = false;
        for (int flap = 0; flap < 3; ++flap) {
            CHECK(morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) {
                      return worker.run(reply);
                  }).undelivered == 1);
        }
        deliver = true;
        CHECK(morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); }).failed ==
              1);
    }
    CHECK(dead.empty());

    deliver = true;
    CHECK(morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); }).deadLettered ==
          1);
    REQUIRE(dead.size() == 1);
    CHECK(dead.front().attempts == 5);
}

TEST_CASE("morph::offline::SyncWorker: the bool ReplayFunction keeps its exact previous meaning", "[sync][issue343]") {
    // `false` must stay "delivered and refused" -- every existing caller is
    // written against that, and silently re-reading it as "undelivered" would
    // turn a poison payload into an item that is retried forever.
    morph::log::ScopedLoggerOverride const guard{[](morph::log::LogLevel, std::string_view) {}};

    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("poison");

    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue, [](const std::string&) { return false; }};
    morph::offline::SyncResult result;
    for (int i = 0; i < 5; ++i) {
        result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
        CHECK(result.undelivered == 0);
    }
    CHECK(result.deadLettered == 1);
    REQUIRE(queue.drain().empty());
}

TEST_CASE("morph::offline::SyncWorker: a throwing detailed replay still charges an attempt", "[sync][issue343]") {
    // Unchanged from the bool contract: a throw is a failure, and the safe
    // reading of an unknown failure is that it may well have been delivered.
    // Treating it as undelivered would retry a poison payload forever.
    morph::log::ScopedLoggerOverride const guard{[](morph::log::LogLevel, std::string_view) {}};

    morph::offline::InMemoryOfflineQueue queue{morph::testing::inlineOwner()};
    (void)queue.enqueue("throws");

    morph::offline::SyncWorker worker{
        morph::testing::inlineOwner(), queue,
        [](const std::string&) -> morph::offline::ReplayOutcome { throw std::runtime_error{"replay blew up"}; }};
    morph::offline::SyncResult result;
    for (int i = 0; i < 5; ++i) {
        result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }
    CHECK(result.deadLettered == 1);
    REQUIRE(queue.drain().empty());
}

// ── The owner rule: a drain runs on the worker's owner ────────────────────────

TEST_CASE("morph::offline::SyncWorker: run() called off its owner drains on the owner", "[sync][owner]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::OwnerStrand owner{pool};
    morph::offline::InMemoryOfflineQueue queue{owner};  // the worker drains it on its owner
    (void)queue.enqueue("one");
    (void)queue.enqueue("two");
    std::atomic<int> replayedOnOwner{0};
    morph::offline::SyncWorker worker{owner, queue, [&](const std::string&) {
                                          if (morph::exec::runningOn(owner)) {
                                              ++replayedOnOwner;
                                          }
                                          return true;
                                      }};
    morph::testing::OwnerProbeRecorder const recorder{owner.coreExecutor()};
    REQUIRE_FALSE(morph::exec::runningOn(owner));

    // Two callers at once, from threads that are not the owner.
    morph::offline::SyncResult first;
    morph::offline::SyncResult second;
    std::thread callerA{[&] {
        first = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }};
    std::thread callerB{[&] {
        second = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    }};
    callerA.join();
    callerB.join();

    CHECK(first.successful + second.successful == 2);
    CHECK(replayedOnOwner.load() == 2);
    CHECK(queue.drain().empty());
    CHECK(recorder.count("SyncWorker::run") == 2U);
    CHECK(recorder.allPosted("SyncWorker::run"));
}

TEST_CASE("morph::offline::SyncWorker: run() called from the app delivers its result on the app's executor",
          "[sync][owner][reply]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::OwnerStrand owner{pool};
    morph::offline::InMemoryOfflineQueue queue{owner};
    (void)queue.enqueue("one");
    morph::offline::SyncWorker worker{owner, queue, [](const std::string&) { return true; }};

    // The app's own executor: not the worker's owner, pumped by this thread.
    morph::exec::MainThreadExecutor app;
    std::atomic<bool> delivered{false};
    std::atomic<bool> deliveredOnApp{false};
    std::atomic<bool> deliveredOnOwner{true};
    morph::offline::SyncResult result;
    worker.run(app).then([&](const morph::offline::SyncResult& drained) {
        deliveredOnApp.store(morph::exec::runningOn(app));
        deliveredOnOwner.store(morph::exec::runningOn(owner));
        result = drained;
        delivered.store(true);
    });

    REQUIRE(morph::testing::pumpOwnerUntil(app, [&] { return delivered.load(); }));
    CHECK(deliveredOnApp.load());
    CHECK_FALSE(deliveredOnOwner.load());
    CHECK(result.successful == 1);
}

// Mutation: replay an item whose budget is spent (it is applied after the host was told it is lost).
TEST_CASE("morph::offline::SyncWorker: an item that could not be removed after its last attempt is not replayed again",
          "[sync][exception]") {
    morph::log::ScopedLoggerOverride const quiet{[](morph::log::LogLevel, std::string_view) {}};
    ThrowingQueue queue{ThrowingVerb::markDoneOnDeadLetter};
    (void)queue.enqueue("item");
    queue.items.front().attempts = 4;
    int replays = 0;
    int lost = 0;
    morph::offline::SyncWorker worker{morph::testing::inlineOwner(), queue,
                                      [&replays](const std::string&) {
                                          ++replays;
                                          return replays > 1;
                                      },
                                      [&lost](const morph::offline::QueueItem&) { ++lost; }};
    CHECK_THROWS(morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); }));
    queue.verb = ThrowingVerb::setAttemptsOnReject;  // the removal works now
    auto const result = morph::testing::awaitAnswer([&](morph::exec::IExecutor& reply) { return worker.run(reply); });
    CHECK(replays == 1);
    CHECK(result.successful == 0);
    CHECK(result.deadLettered == 1);
    CHECK(lost == 2);
}
