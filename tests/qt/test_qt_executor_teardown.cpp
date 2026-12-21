// SPDX-License-Identifier: Apache-2.0
//
// QtExecutor's teardown contract: a task still queued when the executor is
// destroyed is dropped rather than delivered against freed memory, and its
// captures are released by the destruction, not by a later pump.
//
// The nested Completion chain case is a regression test for a use-after-free that segfaulted
// plain, uninstrumented builds 5 runs out of 5 -- it is not a
// sanitizer-only diagnostic.

#include <QCoreApplication>
#include <QEventLoop>
#include <QObject>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/core/executor.hpp>
#include <morph/qt/qt_executor.hpp>
#include <stdexcept>
#include <utility>

namespace {

/// @brief A `Completion` and the `Promise` that settles it, kept together so a
///        chain link can be captured by one `shared_ptr`.
template <typename T>
struct Pending {
    morph::async::Completion<T> completion;
    typename morph::async::Completion<T>::Promise promise;

    explicit Pending(std::pair<morph::async::Completion<T>, typename morph::async::Completion<T>::Promise> pair)
        : completion{std::move(pair.first)}, promise{std::move(pair.second)} {}
};

}  // namespace

TEST_CASE("QtExecutor drops a task still queued when it is destroyed", "[qt][executor][teardown]") {
    // Held outside the executor so the assertion survives its destruction.
    auto ran = std::make_shared<int>(0);

    {
        morph::qt::QtExecutor executor;
        executor.post([ran] { ++*ran; });
        // Destroyed with the event still on the Qt queue, undelivered.
    }

    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    // Not merely "did not crash": the body demonstrably never ran.
    CHECK(*ran == 0);
}

TEST_CASE("QtExecutor releases a queued task's captures when it is destroyed, without a pump",
          "[qt][executor][teardown]") {
    // A task's captures end with the executor, not with the next pass of the event loop: a host that destroys its
    // executor and then reuses what the tasks held (removes a file they kept open, say) need not pump first.
    auto released = std::make_shared<int>(0);
    {
        morph::qt::QtExecutor executor;
        std::shared_ptr<int> const sentinel{new int{0}, [released](int const* value) {
                                                ++*released;
                                                std::default_delete<int const>{}(value);
                                            }};
        executor.post([sentinel] { static_cast<void>(*sentinel); });
        executor.post([sentinel] { static_cast<void>(*sentinel); });
        // The two queued tasks hold the only references left once this scope's copy goes.
    }
    // No processEvents() between the destruction and this check.
    CHECK(*released == 1);
}

TEST_CASE("A capture released by QtExecutor's destruction may post to it; that post is dropped",
          "[qt][executor][teardown]") {
    // A completion's destructor can post its owner a last message. During teardown that post finds the executor
    // releasing its queue and must neither run, nor reach the queue being cleared, nor crash.
    auto ran = std::make_shared<int>(0);
    auto released = std::make_shared<int>(0);
    {
        morph::qt::QtExecutor executor;
        auto* const target = &executor;
        std::shared_ptr<int> const sentinel{new int{0}, [target, ran, released](int const* value) {
                                                ++*released;
                                                target->post([ran] { ++*ran; });
                                                std::default_delete<int const>{}(value);
                                            }};
        executor.post([sentinel] { static_cast<void>(*sentinel); });
    }
    // Required: were the capture still queued, pumping would run its deleter's post against a freed executor.
    REQUIRE(*released == 1);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    CHECK(*ran == 0);
}

TEST_CASE("A QtExecutor destroyed by its own task finishes that task and drops the rest", "[qt][executor][teardown]") {
    // The usual owner of a reply executor is the reply's own callback: the last reference goes inside a task the
    // executor is delivering. The tasks still queued behind it are released by that destruction, before the task
    // that destroyed it returns.
    auto executor = std::make_unique<morph::qt::QtExecutor>();
    auto laterRan = std::make_shared<int>(0);
    auto laterReleased = std::make_shared<int>(0);
    auto releasedWhenDestroyed = std::make_shared<int>(-1);
    auto ranAfterDestroy = std::make_shared<int>(0);
    {
        std::shared_ptr<int> const sentinel{new int{0}, [laterReleased](int const* value) {
                                                ++*laterReleased;
                                                std::default_delete<int const>{}(value);
                                            }};
        executor->post([&executor, laterReleased, releasedWhenDestroyed, ranAfterDestroy] {
            executor.reset();
            *releasedWhenDestroyed = *laterReleased;
            ++*ranAfterDestroy;
        });
        executor->post([sentinel, laterRan] { ++*laterRan; });
    }

    for (int spin = 0; spin < 100 && executor != nullptr; ++spin) {
        QCoreApplication::processEvents();
    }
    REQUIRE(executor == nullptr);
    CHECK(*ranAfterDestroy == 1);
    CHECK(*releasedWhenDestroyed == 1);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    CHECK(*laterRan == 0);
    CHECK(*laterReleased == 1);
}

TEST_CASE("QtExecutor still runs a task posted and delivered while it is alive", "[qt][executor][teardown]") {
    // The guard must not be so eager that it drops ordinary work.
    morph::qt::QtExecutor executor;
    auto ran = std::make_shared<int>(0);
    executor.post([ran] { ++*ran; });

    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    CHECK(*ran == 1);
}

TEST_CASE("A QtExecutor without a context drops what is posted to it, captures included", "[qt][executor][teardown]") {
    auto ran = std::make_shared<int>(0);
    morph::qt::QtExecutor executor{nullptr};
    executor.post([ran] { ++*ran; });

    // The task was released by post() itself: nothing holds a copy of `ran` but this test.
    CHECK(ran.use_count() == 1);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    CHECK(*ran == 0);
}

TEST_CASE("A QtExecutor whose context is destroyed first drops what is posted to it, and still ends cleanly",
          "[qt][executor][teardown]") {
    auto ran = std::make_shared<int>(0);
    auto context = std::make_unique<QObject>();
    morph::qt::QtExecutor executor{context.get()};

    // The context deletes its child receiver with it.
    context.reset();
    executor.post([ran] { ++*ran; });

    CHECK(ran.use_count() == 1);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    CHECK(*ran == 0);
}

TEST_CASE("A QtExecutor task runs inside a scope naming that executor", "[qt][executor][scope]") {
    morph::qt::QtExecutor executor;
    auto const before = morph::exec::runningOn(executor);
    auto during = std::make_shared<bool>(false);
    executor.post([&executor, during] { *during = morph::exec::runningOn(executor); });

    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    CHECK_FALSE(before);
    CHECK(*during);
    CHECK_FALSE(morph::exec::runningOn(executor));
}

TEST_CASE("A nested Completion chain outliving its QtExecutor does not use it after free",
          "[qt][executor][teardown]") {
    // The real shape of the bug. Bridge::executeVia chains three Completions
    // per action, each settled from *inside* the previous one's delivered
    // callback. A caller waiting only on its own top-level completion sees
    // "done" while an intermediate post is still queued -- and that post's
    // body calls post() again for the next link.
    //
    // Joining the worker pool proves every post() *happened*; it says nothing
    // about whether the resulting event was ever *delivered*. Before the
    // guard, pumping after teardown drove that body into a freed executor and
    // segfaulted an uninstrumented build.
    using morph::async::Completion;

    auto workerPool = std::make_unique<morph::exec::ThreadPoolExecutor>(4);
    auto qtExecutor = std::make_unique<morph::qt::QtExecutor>();

    std::atomic<int> outstanding{1};
    auto lastLinkRan = std::make_shared<int>(0);

    auto outer = std::make_shared<Pending<int>>(Completion<int>::makeSettleable(qtExecutor.get()));
    auto inner = std::make_shared<Pending<int>>(Completion<int>::makeSettleable(qtExecutor.get()));
    auto caller = std::make_shared<Pending<int>>(Completion<int>::makeSettleable(qtExecutor.get()));

    caller->completion.onError([lastLinkRan](const std::exception_ptr&) { ++*lastLinkRan; });
    inner->completion.onError([inner, caller](const std::exception_ptr&) {
        caller->promise.reject(std::make_exception_ptr(std::runtime_error{"second"}));
    });
    outer->completion.then([&outstanding, inner](int) {
        inner->promise.reject(std::make_exception_ptr(std::runtime_error{"first"}));
        // Caller-visible "done" -- while inner's own post is still queued.
        --outstanding;
    });

    workerPool->post([outer] { outer->promise.resolve(42); });

    // Unbudgeted processEvents(), deliberately: it returns as soon as the
    // currently-queued events are handled, so the loop exits the instant the
    // caller sees "done" and the *nested* posts are still queued. A budgeted
    // pump (processEvents(AllEvents, 10)) drains the whole chain before
    // teardown and the window this test exists for never opens -- which is
    // how the first draft of this test passed for the wrong reason.
    for (int spin = 0; spin < 5000 && outstanding.load() != 0; ++spin) {
        QCoreApplication::processEvents();
    }
    REQUIRE(outstanding.load() == 0);

    workerPool.reset();  // joins: every post() so far has happened
    qtExecutor.reset();  // freed with an undelivered post still queued

    // Reaching the end of this test *is* the assertion: before the guard,
    // pumping here drove the queued callback's body into a freed executor and
    // the process died with SIGSEGV, taking the whole binary with it.
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    INFO("last chain link ran: " << *lastLinkRan);
    SUCCEED("pumped past executor teardown without a use-after-free");
}

// ── The consequence of dropping: in-flight counters ──────────────────────────
//
// A rung app (bookmarks' `_fetchInFlight`, for one) tracks outstanding
// dispatches with a `shared_ptr<atomic<int>>` that each completion callback
// decrements. Because the decrement lives *inside* the
// `.then`/`.onError` body, and a dropped task's body never runs, a dropped
// completion never decrements -- the queued lambda simply releases its
// `shared_ptr` copy. The counter is therefore only meaningful
// while its executor is alive, which is what those apps' "pump until false,
// then destroy" contract already requires of callers.
//
// This is documented as deliberate rather than fixed: see the invariant on
// `bookmarks::app::App::_fetchInFlight`.

TEST_CASE("A dropped completion never decrements an in-flight counter", "[qt][executor][teardown]") {
    using morph::async::Completion;

    // Exactly the apps' pattern: the counter is held by `shared_ptr` so it
    // outlives the callback, and is raised before the dispatch.
    auto inFlight = std::make_shared<std::atomic<int>>(0);

    SECTION("a dropped .then leaves the counter raised") {
        inFlight->fetch_add(1);
        {
            morph::qt::QtExecutor executor;
            auto pending = std::make_shared<Pending<int>>(Completion<int>::makeSettleable(&executor));
            pending->completion.then([inFlight](int) { inFlight->fetch_sub(1); });
            // Settles now, so the delivery event is queued -- then the
            // executor dies with it still on the queue.
            pending->promise.resolve(1);
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        CHECK(inFlight->load() == 1);
    }

    SECTION("a dropped .onError leaves the counter raised") {
        inFlight->fetch_add(1);
        {
            morph::qt::QtExecutor executor;
            auto pending = std::make_shared<Pending<int>>(Completion<int>::makeSettleable(&executor));
            pending->completion.onError([inFlight](const std::exception_ptr&) { inFlight->fetch_sub(1); });
            pending->promise.reject(std::make_exception_ptr(std::runtime_error{"dropped"}));
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        CHECK(inFlight->load() == 1);
    }
}

TEST_CASE("A delivered completion does decrement the in-flight counter", "[qt][executor][teardown]") {
    // The control case. Without this, the test above would pass just as well
    // against a counter nothing ever decrements.
    using morph::async::Completion;

    auto inFlight = std::make_shared<std::atomic<int>>(0);
    inFlight->fetch_add(1);

    morph::qt::QtExecutor executor;
    auto pending = std::make_shared<Pending<int>>(Completion<int>::makeSettleable(&executor));
    pending->completion.then([inFlight](int) { inFlight->fetch_sub(1); });
    pending->promise.resolve(1);

    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    CHECK(inFlight->load() == 0);
}
