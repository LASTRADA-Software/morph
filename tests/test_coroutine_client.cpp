// SPDX-License-Identifier: Apache-2.0
//
// The client side of docs/spec/core/coroutines.md: a coroutine awaiting a
// morph::async::Completion<T>, started with morph::async::spawn.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/async/Cancellation.hpp>
#include <core/async/ExecutorContext.hpp>
#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>
#include <functional>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/core/coroutine.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/owner_strand.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "compile_checks/completion_await_rvalue_only.hpp"
#include "test_support.hpp"

namespace {

using morph::async::Completion;

/// Pumps @p exec in bounded steps until @p pred holds or the budget is spent.
template <typename Pred>
[[nodiscard]] bool pumpUntil(morph::exec::MainThreadExecutor& exec, Pred pred) {
    auto const deadline = std::chrono::steady_clock::now() + morph::testing::kDefaultWaitBudget;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        exec.runFor(morph::testing::kDefaultWaitStep);
    }
    return true;
}

struct Observed {
    std::optional<int> value;
    std::string error;
    bool cancelled = false;
    std::thread::id resumedOn;
    /// Set immediately before the `co_await`, in the same step that suspends.
    std::atomic<bool> reachedAwait{false};
    std::atomic<bool> finished{false};
};

core::async::Task<void> awaitInto(Completion<int> completion, std::shared_ptr<Observed> seen) {
    try {
        seen->reachedAwait = true;
        int const value = co_await std::move(completion);
        seen->value = value;
    } catch (const core::async::OperationCancelled&) {
        seen->cancelled = true;
    } catch (const std::exception& exc) {
        seen->error = exc.what();
    }
    seen->resumedOn = std::this_thread::get_id();
    seen->finished = true;
}

}  // namespace

TEST_CASE("co_await on a Completion yields the settled value", "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto [completion, promise] = Completion<int>::makeSettleable(&exec);
    auto seen = std::make_shared<Observed>();

    morph::async::spawn(exec, awaitInto(std::move(completion), seen));
    promise.resolve(42);

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE(seen->value == 42);
    REQUIRE(seen->error.empty());
}

namespace {

/// A value whose copy throws while `throws` is set; moving it never does.
struct ThrowOnCopy {
    int value = 0;
    bool throws = false;
    ThrowOnCopy(int held, bool throwing) : value{held}, throws{throwing} {}
    ThrowOnCopy(ThrowOnCopy const& other) : value{other.value}, throws{other.throws} {
        if (throws) {
            throw std::runtime_error{"copy failed"};
        }
    }
    ThrowOnCopy(ThrowOnCopy&&) noexcept = default;
    ThrowOnCopy& operator=(ThrowOnCopy const&) = default;
    ThrowOnCopy& operator=(ThrowOnCopy&&) noexcept = default;
    ~ThrowOnCopy() = default;
};

core::async::Task<void> awaitCopy(Completion<ThrowOnCopy> completion, std::shared_ptr<Observed> seen) {
    try {
        seen->reachedAwait = true;
        ThrowOnCopy const held = co_await std::move(completion);
        seen->value = held.value;
    } catch (const std::exception& exc) {
        seen->error = exc.what();
    }
    seen->finished = true;
}

}  // namespace

// Mutation: copy the settled value without a catch -> the copy's throw is only logged and the coroutine never
// resumes.
TEST_CASE("co_await on a Completion whose value throws while being copied resumes with that exception",
          "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto [completion, promise] = Completion<ThrowOnCopy>::makeSettleable(&exec);
    auto seen = std::make_shared<Observed>();

    morph::async::spawn(exec, awaitCopy(std::move(completion), seen));
    promise.resolve(ThrowOnCopy{1, true});

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    CHECK_FALSE(seen->value.has_value());
    CHECK(seen->error == "copy failed");
}

TEST_CASE("co_await on a rejected Completion rethrows its exception", "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto [completion, promise] = Completion<int>::makeSettleable(&exec);
    auto seen = std::make_shared<Observed>();

    morph::async::spawn(exec, awaitInto(std::move(completion), seen));
    promise.reject(std::make_exception_ptr(std::runtime_error{"rejected on purpose"}));

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE_FALSE(seen->value.has_value());
    REQUIRE(seen->error == "rejected on purpose");
}

TEST_CASE("co_await resumes on the executor, not on the thread that settled the Completion", "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto [completion, promise] = Completion<int>::makeSettleable(&exec);
    auto seen = std::make_shared<Observed>();

    morph::async::spawn(exec, awaitInto(std::move(completion), seen));
    // Nothing runs until the executor is pumped: spawn posts the first step too.
    REQUIRE_FALSE(seen->finished.load());

    std::thread settler{[&promise] { promise.resolve(7); }};
    settler.join();

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE(seen->value == 7);
    REQUIRE(seen->resumedOn == std::this_thread::get_id());
}

TEST_CASE("a stop request withdraws the await and releases the coroutine's captures", "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto [completion, promise] = Completion<int>::makeSettleable(&exec);
    auto seen = std::make_shared<Observed>();
    auto capture = std::make_shared<int>(0);
    std::weak_ptr<int> const captureObserver = capture;

    auto task = [](Completion<int> pending, std::shared_ptr<Observed> observed,
                   std::shared_ptr<int> held) -> core::async::Task<void> {
        static_cast<void>(held);
        co_await awaitInto(std::move(pending), std::move(observed));
    }(std::move(completion), seen, std::move(capture));
    core::async::StopSource stop;
    task.handle().promise().setStopToken(stop.get_token());

    morph::async::spawn(exec, std::move(task));
    // The step that sets the flag is the one that suspends, and runs to its
    // end before `runFor` returns: once seen, the coroutine is suspended on a
    // completion that nothing settles.
    REQUIRE(pumpUntil(exec, [&] { return seen->reachedAwait.load(); }));
    REQUIRE_FALSE(seen->finished.load());
    REQUIRE_FALSE(captureObserver.expired());

    std::thread stopper{[&stop] { stop.request_stop(); }};
    stopper.join();

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE(seen->cancelled);
    REQUIRE(seen->resumedOn == std::this_thread::get_id());
    // The frame has finished and been freed, and the completion's handlers
    // hold none of it.
    REQUIRE(pumpUntil(exec, [&] { return captureObserver.expired(); }));

    // A settlement after the stop reaches nothing.
    promise.resolve(1);
    exec.runFor(std::chrono::milliseconds{20});
    REQUIRE_FALSE(seen->value.has_value());
}

TEST_CASE("co_await on an empty Completion throws std::logic_error without suspending", "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto seen = std::make_shared<Observed>();

    morph::async::spawn(exec, awaitInto(Completion<int>{}, seen));

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE_FALSE(seen->error.empty());
}

TEST_CASE("co_await on a Completion with no callback executor throws std::logic_error without suspending",
          "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto seen = std::make_shared<Observed>();
    auto state = std::make_shared<morph::async::detail::CompletionState<int>>();

    morph::async::spawn(exec, awaitInto(Completion<int>{state, nullptr}, seen));

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE(seen->error.contains("no callback executor"));
}

TEST_CASE("co_await under a stop already requested does not suspend", "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto [completion, promise] = Completion<int>::makeSettleable(&exec);
    auto seen = std::make_shared<Observed>();

    auto task = awaitInto(std::move(completion), seen);
    // Not const: request_stop() is a non-const member in the standard.
    // NOLINTNEXTLINE(misc-const-correctness)
    core::async::StopSource stop;
    stop.request_stop();
    task.handle().promise().setStopToken(stop.get_token());
    morph::async::spawn(exec, std::move(task));

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE(seen->cancelled);
    promise.resolve(1);
    exec.runFor(std::chrono::milliseconds{20});
    REQUIRE_FALSE(seen->value.has_value());
}

TEST_CASE("a stop already requested at co_await off the completion's executor stops the call there",
          "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto const state = std::make_shared<morph::async::detail::CompletionState<int>>();
    state->stopSource = std::make_shared<core::async::StopSource>();
    auto const seen = std::make_shared<Observed>();

    auto const task = awaitInto(Completion<int>{state, &exec}, seen);
    // NOLINTNEXTLINE(misc-const-correctness): request_stop() is non-const
    core::async::StopSource stop;
    static_cast<void>(stop.request_stop());
    task.handle().promise().setStopToken(stop.get_token());
    // Resumed by hand, outside every executor's task: the await answers at
    // once, and the stop is relayed to the call through the completion's
    // executor, not here.
    task.handle().resume();
    REQUIRE(seen->finished.load());
    REQUIRE(seen->cancelled);
    CHECK_FALSE(state->stopSource->stop_requested());

    REQUIRE(pumpUntil(exec, [&] { return state->stopSource->stop_requested(); }));
}

TEST_CASE("a rejection after a stop withdrew the await reaches nothing", "[coroutine][client]") {
    morph::exec::MainThreadExecutor exec;
    auto [completion, promise] = Completion<int>::makeSettleable(&exec);
    auto seen = std::make_shared<Observed>();

    auto task = awaitInto(std::move(completion), seen);
    // NOLINTNEXTLINE(misc-const-correctness): request_stop() is non-const
    core::async::StopSource stop;
    task.handle().promise().setStopToken(stop.get_token());
    morph::async::spawn(exec, std::move(task));
    REQUIRE(pumpUntil(exec, [&] { return seen->reachedAwait.load(); }));

    stop.request_stop();
    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE(seen->cancelled);

    promise.reject(std::make_exception_ptr(std::runtime_error{"settled after the stop"}));
    exec.runFor(std::chrono::milliseconds{20});
    REQUIRE(seen->error.empty());
}

TEST_CASE("co_await outside any resumption context resumes on the completion's executor", "[coroutine][client]") {
    // A completion's owner is serial: a strand over a one-thread pool, so it
    // still delivers off this thread.
    morph::exec::ThreadPoolExecutor callbacksPool{1};
    morph::exec::OwnerStrand callbacks{callbacksPool};
    auto [completion, promise] = Completion<int>::makeSettleable(&callbacks);
    auto seen = std::make_shared<Observed>();

    // Started by hand rather than spawned, so no resumption context is current.
    auto task = awaitInto(std::move(completion), seen);
    task.handle().resume();
    REQUIRE(seen->reachedAwait.load());
    promise.resolve(7);

    REQUIRE(morph::testing::waitUntil([&] { return seen->finished.load(); }));
    // One thread: once this task has run, the resumption before it has
    // returned, and the frame may be destroyed.
    std::atomic<bool> drained{false};
    callbacks.post([&] { drained = true; });
    REQUIRE(morph::testing::waitUntil([&] { return drained.load(); }));
    REQUIRE(seen->value == 7);
    REQUIRE(seen->resumedOn != std::this_thread::get_id());
}

TEST_CASE("a stop outside any resumption context resumes the await on the completion's executor",
          "[coroutine][client]") {
    // A completion's owner is serial: a strand over a one-thread pool, so it
    // still delivers off this thread.
    morph::exec::ThreadPoolExecutor callbacksPool{1};
    morph::exec::OwnerStrand callbacks{callbacksPool};
    auto [completion, promise] = Completion<int>::makeSettleable(&callbacks);
    auto seen = std::make_shared<Observed>();

    auto task = awaitInto(std::move(completion), seen);
    // NOLINTNEXTLINE(misc-const-correctness): request_stop() is non-const
    core::async::StopSource stop;
    task.handle().promise().setStopToken(stop.get_token());
    task.handle().resume();
    REQUIRE(seen->reachedAwait.load());

    // Requested here; the resumption is posted to the completion's executor,
    // never run on the requesting thread.
    stop.request_stop();
    REQUIRE(morph::testing::waitUntil([&] { return seen->finished.load(); }));
    std::atomic<bool> drained{false};
    callbacks.post([&] { drained = true; });
    REQUIRE(morph::testing::waitUntil([&] { return drained.load(); }));
    REQUIRE(seen->cancelled);
    REQUIRE(seen->resumedOn != std::this_thread::get_id());
}

namespace {

/// What a coroutine observed after its `co_await`.
struct ResumeObserved {
    std::optional<int> value;
    bool ranOnOwner = false;
    std::thread::id resumedOn;
    std::atomic<bool> reachedAwait{false};
    std::atomic<bool> finished{false};
};

/// Awaits @p completion, then records whether it is running inside a task of
/// @p owner.
core::async::Task<void> awaitThenObserve(Completion<int> completion, std::shared_ptr<ResumeObserved> seen,
                                         morph::exec::IExecutor* owner) {
    seen->reachedAwait = true;
    seen->value = co_await std::move(completion);
    seen->ranOnOwner = morph::exec::runningOn(*owner);
    seen->resumedOn = std::this_thread::get_id();
    seen->finished = true;
}

}  // namespace

TEST_CASE("a spawned coroutine that awaits a Completion of another executor resumes on its own executor",
          "[coroutine][client][scope]") {
    morph::exec::MainThreadExecutor owner;
    // A completion's owner is serial: a strand over a one-thread pool, so it
    // still delivers off this thread.
    morph::exec::ThreadPoolExecutor callbacksPool{1};
    morph::exec::OwnerStrand callbacks{callbacksPool};
    auto [completion, promise] = Completion<int>::makeSettleable(&callbacks);
    auto seen = std::make_shared<ResumeObserved>();

    morph::async::spawn(owner, awaitThenObserve(std::move(completion), seen, &owner));
    REQUIRE(pumpUntil(owner, [&] { return seen->reachedAwait.load(); }));
    promise.resolve(11);

    REQUIRE(pumpUntil(owner, [&] { return seen->finished.load(); }));
    CHECK(seen->value == 11);
    CHECK(seen->ranOnOwner);
    CHECK(seen->resumedOn == std::this_thread::get_id());
}

TEST_CASE("a coroutine started inside an executor's task resumes there, not on the completion's executor",
          "[coroutine][client][scope]") {
    morph::exec::MainThreadExecutor owner;
    // A completion's owner is serial: a strand over a one-thread pool, so it
    // still delivers off this thread.
    morph::exec::ThreadPoolExecutor callbacksPool{1};
    morph::exec::OwnerStrand callbacks{callbacksPool};
    auto [completion, promise] = Completion<int>::makeSettleable(&callbacks);
    auto seen = std::make_shared<ResumeObserved>();

    // Created suspended, then started by hand inside a task of `owner`, so the
    // only thing that says where it runs is the scope `owner` states around
    // that task.
    auto task = awaitThenObserve(std::move(completion), seen, &owner);
    owner.post([&] { task.handle().resume(); });
    REQUIRE(owner.runOnce());
    REQUIRE(seen->reachedAwait.load());
    promise.resolve(12);

    REQUIRE(pumpUntil(owner, [&] { return seen->finished.load(); }));
    CHECK(seen->value == 12);
    CHECK(seen->ranOnOwner);
    CHECK(seen->resumedOn == std::this_thread::get_id());
    // The completion's executor is the fallback only; drain it so nothing of
    // the coroutine is still running there when `task` is destroyed.
    std::atomic<bool> drained{false};
    callbacks.post([&] { drained = true; });
    REQUIRE(morph::testing::waitUntil([&] { return drained.load(); }));
}

namespace {

/// An executor that refuses every task, as a full queue would.
class RefusingExecutor : public morph::exec::IExecutor {
public:
    void post(std::function<void()> /*task*/) override { throw std::runtime_error{"executor refused the task"}; }
};

}  // namespace

TEST_CASE("co_await whose handler cannot be attached rethrows at the co_await and leaves nothing attached",
          "[coroutine][client]") {
    // The awaiting coroutine is not on the completion's executor, so the
    // attach is posted there -- and that executor refuses it, inside
    // await_suspend. The settle's own delivery was refused already: the settle
    // throws to its caller, and the state stays settled.
    RefusingExecutor refusing;
    auto [completion, promise] = Completion<int>::makeSettleable(&refusing);
    REQUIRE_THROWS_AS(promise.resolve(5), std::runtime_error);
    morph::exec::MainThreadExecutor exec;
    auto seen = std::make_shared<Observed>();

    morph::async::spawn(exec, awaitInto(std::move(completion), seen));

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    REQUIRE(seen->error == "executor refused the task");
    REQUIRE_FALSE(seen->value.has_value());
    REQUIRE_FALSE(seen->cancelled);
}

namespace {

/// Runs every task inline, then -- once armed -- reports the outermost post as
/// failed anyway, after the task has run: a queue that accepted the work and
/// then threw on its way out.
class RunsThenThrowsExecutor : public morph::exec::IExecutor {
public:
    void armThrowAfterRunning() { _throwAfterRunning = true; }

    void post(std::function<void()> task) override {
        ++_depth;
        {
            // The task runs as one of this executor's, as a real queue's would.
            ::core::async::ExecutorScope const scope{coreExecutor()};
            task();
        }
        --_depth;
        if (_throwAfterRunning && _depth == 0) {
            throw std::runtime_error{"post failed after running the task"};
        }
    }

private:
    bool _throwAfterRunning = false;
    int _depth = 0;
};

}  // namespace

TEST_CASE("co_await whose attach settles the await before its post fails resumes with the value, once",
          "[coroutine][client]") {
    // The attach is posted to the completion's executor, which runs it inline:
    // the completion is already settled, so the attached handler settles the
    // await and queues the resumption on `exec` -- and only then does the post
    // throw. The await is already answered, so the throw must not reach the
    // coroutine as well.
    RunsThenThrowsExecutor executor;
    auto [completion, promise] = Completion<int>::makeSettleable(&executor);
    promise.resolve(5);
    executor.armThrowAfterRunning();
    morph::exec::MainThreadExecutor exec;
    auto seen = std::make_shared<Observed>();

    morph::async::spawn(exec, awaitInto(std::move(completion), seen));

    REQUIRE(pumpUntil(exec, [&] { return seen->finished.load(); }));
    CHECK(seen->value == 5);
    CHECK(seen->error.empty());
    CHECK_FALSE(seen->cancelled);
}
