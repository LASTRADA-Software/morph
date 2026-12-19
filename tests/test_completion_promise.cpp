// SPDX-License-Identifier: Apache-2.0

// Covers the public "settleable promise" seam for `morph::async::Completion<T>`
// a test-facing way to construct a `Completion<T>` it
// can resolve on demand, without reaching into `morph::async::detail::CompletionState<T>`.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/core/logger.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "test_support.hpp"

using SyncExec = morph::testing::InlineExecutor;

TEST_CASE("morph::async::Completion::makeSettleable resolves the paired Completion via resolve()",
          "[completion][promise]") {
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    int received = -1;
    completion.then([&](int val) { received = val; });

    promise.resolve(42);
    REQUIRE(received == 42);
}

TEST_CASE("morph::async::Completion::makeSettleable rejects the paired Completion via reject()",
          "[completion][promise]") {
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    bool errorFired = false;
    completion.onError([&](const std::exception_ptr& exc) {
        try {
            std::rethrow_exception(exc);
        } catch (const std::runtime_error& ex) {
            errorFired = (std::string{ex.what()} == "settle failure");
        }
    });

    promise.reject(std::make_exception_ptr(std::runtime_error{"settle failure"}));
    REQUIRE(errorFired);
}

TEST_CASE("morph::async::Completion::makeSettleable: then() attached after resolve() fires immediately",
          "[completion][promise]") {
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    promise.resolve(7);

    int received = -1;
    completion.then([&](int val) { received = val; });
    REQUIRE(received == 7);
}

TEST_CASE("morph::async::Completion::makeSettleable: resolve() after reject() is a no-op (first result wins)",
          "[completion][promise]") {
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    bool errorFired = false;
    completion.onError([&](const std::exception_ptr&) { errorFired = true; });

    promise.reject(std::make_exception_ptr(std::runtime_error{"first"}));
    promise.resolve(99);  // must not overwrite the already-settled error

    REQUIRE(errorFired);
}

TEST_CASE("morph::async::Completion::makeSettleable works with a null executor (write-only endpoint)",
          "[completion][promise]") {
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(nullptr);

    bool handlerRan = false;
    completion.then([&](int) { handlerRan = true; });

    promise.resolve(1);
    REQUIRE_FALSE(handlerRan);  // no executor: never delivered, but must not throw/crash
}

TEST_CASE("morph::async::Completion::makeSettleable: Promise<T> does not expose CompletionState",
          "[completion][promise]") {
    // Compile-time-ish check: Promise<T> is usable without ever naming
    // morph::async::detail::CompletionState<T>. If this test compiles and
    // links, the seam does not require reaching into `detail`.
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<std::string>::makeSettleable(&exec);
    (void)completion;
    promise.resolve("ok");
    SUCCEED();
}

// ── A null exception_ptr must not settle the error arm ─────────────────────
//
// `setException(nullptr)` used to set `ready` while leaving `error` falsy — a
// state neither `attachOnError` (which tests `ready && error`) nor `attachThen`
// (which tests `ready && value`) can act on. Every handler attached afterwards
// was silently discarded: not fired, not queued, and not even reported by the
// orphan logger, since `attachOnError` sets `onErrAttached` on entry. The
// completion simply never resolved for that caller, in either direction.
//
// `Promise<T>::reject()` takes the `exception_ptr` by value and does not
// document a non-null precondition, so `reject(nullptr)` is a call an ordinary
// caller can make today — and a forwarding producer (`.onError([state](auto e)
// { state->setException(e); })`, of which there are about ten in the tree)
// propagates whatever it is handed. The guard therefore lives in
// `CompletionState::setException` rather than at any one producer.

TEST_CASE("morph::async::Completion::makeSettleable: reject(nullptr) still reaches an onError attached afterwards",
          "[completion][promise][issue347]") {
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    promise.reject(nullptr);

    bool errorFired = false;
    completion.onError([&](const std::exception_ptr& exc) { errorFired = (exc != nullptr); });
    REQUIRE(errorFired);
}

TEST_CASE(
    "morph::async::Completion::makeSettleable: reject(nullptr) hands an already-attached handler a real exception",
    "[completion][promise][issue347]") {
    // The other half of the same defect: a handler attached *before* the null
    // rejection did fire, but with a null `exception_ptr` — and
    // `std::rethrow_exception` requires a non-null argument, so the idiomatic
    // handler body (including morph's own orphan logger) was undefined
    // behaviour. Whatever is substituted must be rethrowable.
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    bool sawNonNull = false;
    bool rethrowWorked = false;
    completion.onError([&](const std::exception_ptr& exc) {
        sawNonNull = (exc != nullptr);
        if (!sawNonNull) {
            return;  // rethrowing a null exception_ptr is UB; do not.
        }
        try {
            std::rethrow_exception(exc);
        } catch (const std::exception&) {
            rethrowWorked = true;
        } catch (...) {
        }
    });

    promise.reject(nullptr);
    CHECK(sawNonNull);
    REQUIRE(rethrowWorked);
}

TEST_CASE("morph::async::Completion::makeSettleable: reject(nullptr) settles the completion rather than wedging it",
          "[completion][promise][issue347]") {
    // Before the fix this state was dead in both directions: `ready` was set,
    // so `setValue` returned early and `attachThen` found no value, while
    // `attachOnError` found no error. Neither arm could ever fire again, from
    // any caller. After the fix it is an ordinary settled-with-error state, so
    // first-result-wins still holds and the success arm stays silent.
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    promise.reject(nullptr);

    bool thenFired = false;
    int errorCount = 0;
    completion.then([&](int) { thenFired = true; }).onError([&](const std::exception_ptr&) { ++errorCount; });
    CHECK_FALSE(thenFired);
    CHECK(errorCount == 1);

    // A later resolve() must not revive it -- the first result already won.
    promise.resolve(7);
    CHECK_FALSE(thenFired);

    // ...and a second onError still fires against the settled error, exactly
    // as it would for a rejection carrying a caller-supplied exception.
    int secondCount = 0;
    completion.onError([&](const std::exception_ptr& exc) { secondCount += (exc != nullptr) ? 1 : 0; });
    CHECK(secondCount == 1);
}

// ── CP1/CP2: resolve()/reject() on a moved-from Promise are safe no-ops ─────
//
// `Promise<T>` is move-only (mirroring `Completion<T>`). The default-generated
// move constructor leaves the moved-from object's `_state` null, and both
// `resolve()`/`reject()` document this as a no-op -- but no existing test
// actually moves a `Promise` and then calls a method on the object left
// behind.

TEST_CASE("morph::async::Completion::makeSettleable: resolve() on a moved-from Promise is a no-op",
          "[completion][promise]") {
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    auto movedTo = std::move(promise);  // `promise`'s _state is now null

    int received = -1;
    int fires = 0;
    completion.then([&](int val) {
        received = val;
        ++fires;
    });

    // NOLINTNEXTLINE(bugprone-use-after-move,hicpp-invalid-access-moved) -- exactly what CP1 tests.
    REQUIRE_NOTHROW(promise.resolve(-1));  // moved-from: must not touch the shared state
    CHECK(fires == 0);

    movedTo.resolve(42);  // the real settle, through the promise that still owns the state
    CHECK(fires == 1);
    CHECK(received == 42);

    // The moved-from Promise staying inert also means it cannot double-settle
    // what the moved-to one already resolved.
    // NOLINTNEXTLINE(bugprone-use-after-move,hicpp-invalid-access-moved)
    REQUIRE_NOTHROW(promise.resolve(-2));
    CHECK(fires == 1);
    CHECK(received == 42);
}

TEST_CASE("morph::async::Completion::makeSettleable: reject() on a moved-from Promise is a no-op",
          "[completion][promise]") {
    SyncExec exec;
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(&exec);

    auto movedTo = std::move(promise);  // `promise`'s _state is now null

    int errorCount = 0;
    completion.onError([&](const std::exception_ptr&) { ++errorCount; });

    // NOLINTNEXTLINE(bugprone-use-after-move,hicpp-invalid-access-moved) -- exactly what CP2 tests.
    REQUIRE_NOTHROW(promise.reject(std::make_exception_ptr(std::runtime_error{"moved-from, must be ignored"})));
    CHECK(errorCount == 0);

    movedTo.reject(std::make_exception_ptr(std::runtime_error{"real rejection"}));
    CHECK(errorCount == 1);

    // Still inert afterwards: does not double-settle the already-rejected completion.
    // NOLINTNEXTLINE(bugprone-use-after-move,hicpp-invalid-access-moved)
    REQUIRE_NOTHROW(promise.reject(std::make_exception_ptr(std::runtime_error{"still ignored"})));
    CHECK(errorCount == 1);
}

// ── A promise dropped unsettled ────────────────────────────────────────────
//
// The rule: dropping one posts nothing and logs nothing, and its completion
// stays pending. A promise is dropped with the task that holds it, and an
// event loop frees the tasks of an executor that is already destroyed, so a
// post from the drop would be a call on freed memory.

namespace {

/// What the loop behind a `LoopLikeExecutor` holds: its queue outlives the executor, as Qt's event queue does.
struct Loop {
    std::deque<std::function<void()>> queue;
    std::size_t posts = 0;

    void turn() {
        while (!queue.empty()) {
            auto const task = std::move(queue.front());
            queue.pop_front();
            task();
        }
    }
};

/// An executor over a loop it does not own.
class LoopLikeExecutor final : public morph::exec::IExecutor {
public:
    explicit LoopLikeExecutor(Loop& loop) : _loop{&loop} {}
    void post(std::function<void()> task) override {
        ++_loop->posts;
        _loop->queue.emplace_back([this, task = std::move(task)] {
            ::core::async::ExecutorScope const scope{coreExecutor()};
            task();
        });
    }

private:
    Loop* _loop;
};

}  // namespace

// Mutation: reject an unsettled state in ~Promise — the drop posts, the handlers run.
TEST_CASE("morph::async::Completion: a promise dropped unsettled leaves its completion pending, silently",
          "[completion][promise][dropped]") {
    int records = 0;
    morph::log::ScopedLoggerOverride const log{[&records](morph::log::LogLevel, std::string_view) { ++records; },
                                               morph::log::LogLevel::debug};
    Loop loop;
    LoopLikeExecutor exec{loop};
    int handled = 0;
    auto const capture = std::make_shared<int>(0);
    {
        auto settleable = morph::async::Completion<int>::makeSettleable(&exec);
        settleable.first.then([&handled, capture](int) { ++handled; }).onError([&handled](const std::exception_ptr&) {
            ++handled;
        });
        std::optional promise{std::move(settleable.second)};
        SECTION("by destroying it") { promise.reset(); }
        SECTION("by assigning another promise over it") {
            auto other = morph::async::Completion<int>::makeSettleable(nullptr);
            *promise = std::move(other.second);
        }
        loop.turn();
        CHECK(loop.posts == 0);
        CHECK(handled == 0);
        CHECK_FALSE(settleable.first.state()->ready.load());

        // The handle alone holds the state now: a handler can still be attached, and never runs.
        settleable.first.onError([&handled](const std::exception_ptr&) { ++handled; });
        loop.turn();
        CHECK(handled == 0);
        CHECK(capture.use_count() == 2);
    }
    // The handlers went with the handle, and no orphan was logged.
    CHECK(capture.use_count() == 1);
    CHECK(records == 0);
}

TEST_CASE("morph::async::Completion: dropping a moved-from promise leaves the live one to settle",
          "[completion][promise][dropped]") {
    SyncExec exec;
    auto settleable = morph::async::Completion<int>::makeSettleable(&exec);
    int received = 0;
    int failures = 0;
    settleable.first.then([&](int val) { received = val; }).onError([&](const std::exception_ptr&) { ++failures; });
    std::optional from{std::move(settleable.second)};
    auto live = std::move(*from);
    from.reset();
    live.resolve(3);
    CHECK(received == 3);
    CHECK(failures == 0);
}

// Mutation: reject an unsettled state in ~Promise — the loop's turn posts to the executor that is gone.
TEST_CASE("morph::async::Completion: a promise dropped after its executor is gone does not touch the executor",
          "[completion][promise][dropped]") {
    int records = 0;
    morph::log::ScopedLoggerOverride const log{[&records](morph::log::LogLevel, std::string_view) { ++records; },
                                               morph::log::LogLevel::debug};
    Loop loop;
    auto exec = std::make_unique<LoopLikeExecutor>(loop);
    auto settleable = morph::async::Completion<int>::makeSettleable(exec.get());
    exec->post([promise = std::make_shared<morph::async::Completion<int>::Promise>(std::move(settleable.second))] {
        promise->resolve(1);
    });
    REQUIRE(loop.posts == 1);
    // The executor ends with its task still queued, and the loop frees the task afterwards. The executor's storage
    // is kept, so that a post from the drop is counted rather than undefined.
    loop.queue.clear();
    CHECK(loop.posts == 1);
    CHECK(loop.queue.empty());
    CHECK_FALSE(settleable.first.state()->ready.load());
    CHECK(records == 0);
}
