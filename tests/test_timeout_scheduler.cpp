// SPDX-License-Identifier: Apache-2.0
//
// Direct unit coverage for morph::async::detail::TimeoutScheduler, in the
// build whose IoLoop owns a thread -- see io_loop.hpp's @file comment for the
// single-threaded WebAssembly build, which this file's own target never
// compiles. Bridge::executeVia and RemoteServer only ever call
// schedule()/cancel() with callbacks that don't throw, so this file covers
// the cases they don't: a callback that throws is logged and swallowed rather
// than propagating out of the loop's thread, cancel() releases what a
// callback captured on the loop, and the destructor drops what is still
// pending instead of waiting for it. It also holds the owner rule: both verbs
// called off the loop run their bodies on it.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/core/detail/saturating_deadline.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/io_loop.hpp>
#include <morph/core/timeout_scheduler.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <stdexcept>
#include <thread>

#include "test_support.hpp"

using morph::async::detail::TimeoutScheduler;
using namespace std::chrono_literals;

namespace {

// Polls until predicate is true or the deadline elapses, to avoid a
// fixed-sleep race between the test thread and the scheduler's background
// thread invoking the callback.
template <typename Predicate>
bool waitFor(Predicate predicate, std::chrono::milliseconds timeout = 2s) {
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return predicate();
}

}  // namespace

TEST_CASE("TimeoutScheduler: a callback throwing std::exception is logged and swallowed", "[timeout_scheduler]") {
    TimeoutScheduler scheduler;
    std::atomic<bool> fired{false};

    scheduler.schedule(1ms, [&fired] {
        fired = true;
        throw std::runtime_error{"boom"};
    });

    // The scheduler thread must survive the throw: the callback still runs
    // (fired becomes true) and the destructor below still joins cleanly
    // instead of std::terminate-ing on an escaped exception.
    REQUIRE(waitFor([&] { return fired.load(); }));
}

TEST_CASE("TimeoutScheduler: a callback throwing a non-std::exception is logged and swallowed",
          "[timeout_scheduler]") {
    TimeoutScheduler scheduler;
    std::atomic<bool> fired{false};

    scheduler.schedule(1ms, [&fired] {
        fired = true;
        throw 42;  // NOLINT(hicpp-exception-baseclass) -- exercises the catch(...) arm deliberately.
    });

    REQUIRE(waitFor([&] { return fired.load(); }));
}

TEST_CASE("TimeoutScheduler: a callback that throws does not stop later callbacks from firing",
          "[timeout_scheduler]") {
    TimeoutScheduler scheduler;
    std::atomic<bool> secondFired{false};

    scheduler.schedule(1ms, [] { throw std::runtime_error{"first callback throws"}; });
    scheduler.schedule(5ms, [&secondFired] { secondFired = true; });

    REQUIRE(waitFor([&] { return secondFired.load(); }));
}

TEST_CASE("TimeoutScheduler: cancel() on an unknown handle is a no-op", "[timeout_scheduler]") {
    TimeoutScheduler scheduler;
    // Never returned by schedule() on this instance -- exercises the
    // not-found arm of cancel() without racing a real entry.
    scheduler.cancel(TimeoutScheduler::Handle{999999});
    SUCCEED("cancel() on an unknown handle returned without firing or throwing");
}

TEST_CASE("TimeoutScheduler: cancel() before the deadline prevents the callback from firing", "[timeout_scheduler]") {
    TimeoutScheduler scheduler;
    std::atomic<bool> fired{false};

    auto const handle = scheduler.schedule(50ms, [&fired] { fired = true; });
    scheduler.cancel(handle);

    // Give the (cancelled) deadline time to have elapsed, then confirm the
    // callback never ran.
    std::this_thread::sleep_for(80ms);
    REQUIRE_FALSE(fired.load());
}

TEST_CASE("TimeoutScheduler: cancel() releases the callback's captures on the loop", "[timeout_scheduler]") {
    morph::exec::IoLoop loop;
    TimeoutScheduler scheduler{loop};
    auto token = std::make_shared<int>(0);
    std::weak_ptr<int> const observer = token;

    // Far enough out that nothing but cancel() can release it within the case.
    auto const handle = scheduler.schedule(60s, [token = std::move(token)] { static_cast<void>(token); });
    scheduler.cancel(handle);

    // Released by the loop's task, after cancel() returned: a task posted
    // after the cancel runs after it, so by then the capture is gone.
    bool releasedBeforeNextTask = false;
    loop.runAndWait([&] { releasedBeforeNextTask = observer.expired(); });
    REQUIRE(releasedBeforeNextTask);
}

// ── The owner rule: the loop is the only thread that touches the state ──────
//
// Each verb is called from this test's own thread, which is not the loop's;
// the body it posts reports, from inside, whether it runs as a task of the
// loop. Run inline instead, the body reports `onOwner == false`.

TEST_CASE("TimeoutScheduler: schedule() and cancel() called off the loop run their bodies on it",
          "[timeout_scheduler][owner]") {
    morph::exec::IoLoop loop;
    morph::testing::OwnerProbeRecorder const recorder{loop.loop()};
    TimeoutScheduler scheduler{loop};
    REQUIRE_FALSE(morph::exec::runningOn(static_cast<core::async::IExecutor const&>(loop.loop())));

    auto const handle = scheduler.schedule(60s, [] {});
    scheduler.cancel(handle);
    loop.runAndWait([] {});  // both posts have run once this has

    CHECK(recorder.count("TimeoutScheduler::schedule") == 1U);
    CHECK(recorder.allPosted("TimeoutScheduler::schedule"));
    CHECK(recorder.count("TimeoutScheduler::cancel") == 1U);
    CHECK(recorder.allPosted("TimeoutScheduler::cancel"));
}

TEST_CASE("TimeoutScheduler: two schedulers on one IoLoop fire on the same thread", "[timeout_scheduler][owner]") {
    morph::exec::IoLoop loop;
    TimeoutScheduler first{loop};
    TimeoutScheduler second{loop};
    std::atomic<bool> firstOnLoop{false};
    std::atomic<bool> secondOnLoop{false};
    std::atomic<int> fired{0};
    auto const onLoop = [&loop] {
        return morph::exec::runningOn(static_cast<core::async::IExecutor const&>(loop.loop()));
    };

    first.schedule(1ms, [&] {
        firstOnLoop = onLoop();
        ++fired;
    });
    second.schedule(1ms, [&] {
        secondOnLoop = onLoop();
        ++fired;
    });
    REQUIRE(waitFor([&] { return fired.load() == 2; }));
    CHECK(firstOnLoop.load());
    CHECK(secondOnLoop.load());
}

TEST_CASE("TimeoutScheduler: destroyed from inside its own callback, on the loop, it does not wait on itself",
          "[timeout_scheduler][owner]") {
    morph::exec::IoLoop loop;
    auto scheduler = std::make_unique<TimeoutScheduler>(loop);
    std::atomic<bool> destroyed{false};
    auto* const raw = scheduler.get();
    raw->schedule(1ms, [&scheduler, &destroyed] {
        scheduler.reset();
        destroyed = true;
    });
    REQUIRE(waitFor([&] { return destroyed.load(); }));
}

TEST_CASE("TimeoutScheduler: the destructor drops pending callbacks without firing them", "[timeout_scheduler]") {
    std::atomic<bool> fired{false};
    std::weak_ptr<int> observer;
    auto const started = std::chrono::steady_clock::now();
    {
        TimeoutScheduler scheduler;
        auto token = std::make_shared<int>(0);
        observer = token;
        scheduler.schedule(60s, [&fired, token = std::move(token)] {
            static_cast<void>(token);
            fired = true;
        });
    }
    auto const elapsed = std::chrono::steady_clock::now() - started;

    // Dropped, not fired, and not waited for: a destructor that let the
    // deadline run out would take the full minute and set `fired`.
    REQUIRE_FALSE(fired.load());
    REQUIRE(observer.expired());
    REQUIRE(elapsed < 10s);
}

// ── What `cancel()` does about a callback that has already started ───────────
//
// The header states the distinction these two cases make:
// `cancel()` stops a callback that has not started, and returns *without
// waiting* for one that has. Only `~TimeoutScheduler` means "no callback is in
// flight", because only it joins. Both halves are asserted below so the prose
// is measured rather than asserted: the first case fails if `cancel()` ever
// starts waiting, the second fails if the destructor ever stops joining.

TEST_CASE("TimeoutScheduler: cancel() returns while the callback it names is still running", "[timeout_scheduler]") {
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::atomic<bool> finished{false};

    TimeoutScheduler scheduler;
    auto const handle = scheduler.schedule(1ms, [&] {
        entered = true;
        // Bounded so a regression fails the case rather than wedging the suite.
        (void)waitFor([&] { return release.load(); }, 5s);
        finished = true;
    });

    REQUIRE(waitFor([&] { return entered.load(); }));

    // The callback is provably inside its body here, and `run()` erased the
    // entry before invoking it -- so this takes cancel()'s not-found branch and
    // returns at once. Nothing stops or waits for the callback.
    scheduler.cancel(handle);
    REQUIRE_FALSE(finished.load());

    release = true;
    REQUIRE(waitFor([&] { return finished.load(); }));
}

TEST_CASE("TimeoutScheduler: the destructor -- unlike cancel() -- waits for a running callback",
          "[timeout_scheduler]") {
    std::atomic<bool> entered{false};
    std::atomic<bool> finished{false};

    {
        TimeoutScheduler scheduler;
        scheduler.schedule(1ms, [&] {
            entered = true;
            std::this_thread::sleep_for(50ms);
            finished = true;
        });
        REQUIRE(waitFor([&] { return entered.load(); }));
    }  // ~TimeoutScheduler joins its thread here.

    // The contrast that makes the cancel() case above a real distinction rather
    // than a timing accident: this one *is* "no callback in flight afterwards".
    REQUIRE(finished.load());
}

TEST_CASE("TimeoutScheduler: a dropped callback's capture may call back into the scheduler it is dropped by",
          "[timeout_scheduler]") {
    // Cancels its own entry from its destructor: when the scheduler drops the
    // callback holding the last reference to this, that destructor runs inside
    // ~TimeoutScheduler and calls cancel() on the scheduler being destroyed.
    struct CancelOnDestroy {
        TimeoutScheduler* scheduler = nullptr;
        TimeoutScheduler::Handle other{};
        std::atomic<bool>* destroyed = nullptr;
        CancelOnDestroy() = default;
        CancelOnDestroy(const CancelOnDestroy&) = delete;
        CancelOnDestroy& operator=(const CancelOnDestroy&) = delete;
        CancelOnDestroy(CancelOnDestroy&&) = delete;
        CancelOnDestroy& operator=(CancelOnDestroy&&) = delete;
        ~CancelOnDestroy() {
            scheduler->cancel(other);
            *destroyed = true;
        }
    };

    std::atomic<bool> destroyed{false};
    {
        TimeoutScheduler scheduler;
        auto guard = std::make_shared<CancelOnDestroy>();
        guard->scheduler = &scheduler;
        guard->destroyed = &destroyed;
        guard->other = scheduler.schedule(60s, [] {});
        scheduler.schedule(60s, [guard] { static_cast<void>(guard); });
        guard.reset();
        REQUIRE_FALSE(destroyed.load());
    }
    // The destructor released the capture, whose cancel() found the scheduler
    // whole: its lock usable and the other entry already taken out.
    REQUIRE(destroyed.load());
}

TEST_CASE("TimeoutScheduler: destroyed with a timer still armed, it retires the timer and never runs its callback",
          "[timeout_scheduler]") {
    std::atomic<bool> ran{false};
    {
        TimeoutScheduler scheduler;
        static_cast<void>(scheduler.schedule(1h, [&] { ran = true; }));
        // Requests reach the loop in order, so once this one has fired the one
        // above is armed: the destructor then has a timer to retire.
        std::atomic<bool> armed{false};
        static_cast<void>(scheduler.schedule(0ms, [&] { armed = true; }));
        REQUIRE(morph::testing::waitUntil([&] { return armed.load(); }));
    }
    REQUIRE_FALSE(ran.load());
}

namespace {

// Timers armed on @p loop's event loop, read on the loop's own thread.
std::size_t armedTimers(morph::exec::IoLoop& loop) {
    std::size_t count = 0;
    loop.runAndWait([&loop, &count] { count = loop.loop().pendingTimerCount(); });
    return count;
}

}  // namespace

TEST_CASE("TimeoutScheduler: cancel() retires the loop's timer, not only the callback", "[timeout_scheduler]") {
    morph::exec::IoLoop loop;
    TimeoutScheduler scheduler{loop};
    auto const before = armedTimers(loop);

    auto const handle = scheduler.schedule(1h, [] {});
    REQUIRE(armedTimers(loop) == before + 1);

    scheduler.cancel(handle);
    CHECK(armedTimers(loop) == before);
}

TEST_CASE("TimeoutScheduler: destruction retires every loop timer it armed", "[timeout_scheduler]") {
    morph::exec::IoLoop loop;
    auto const before = armedTimers(loop);
    {
        TimeoutScheduler scheduler{loop};
        static_cast<void>(scheduler.schedule(1h, [] {}));
        static_cast<void>(scheduler.schedule(2h, [] {}));
        REQUIRE(armedTimers(loop) == before + 2);
    }
    CHECK(armedTimers(loop) == before);
}

TEST_CASE("TimeoutScheduler: 0 is never a handle, so cancel(0) cancels nothing", "[timeout_scheduler]") {
    // `delay()` cancels its handle on a stop without knowing whether its timer
    // was armed yet, and 0 is the value it holds until then.
    TimeoutScheduler scheduler;
    std::atomic<int> fired{0};
    for (int i = 0; i < 3; ++i) {
        CHECK(scheduler.schedule(1ms, [&fired] { fired.fetch_add(1); }) != 0);
    }
    scheduler.cancel(0);
    REQUIRE(waitFor([&] { return fired.load() == 3; }));
}

// Mutation: start the thread for a Caller loop too (the callback fires on another thread).
TEST_CASE("TimeoutScheduler: on a caller-driven loop, a callback fires in the driving thread's turn",
          "[timeout_scheduler][caller]") {
    morph::exec::IoLoop loop{morph::exec::IoLoopDriver::Caller};
    TimeoutScheduler scheduler{loop};
    bool fired = false;
    bool cancelledFired = false;
    std::thread::id where;
    static_cast<void>(scheduler.schedule(5ms, [&] {
        fired = true;
        where = std::this_thread::get_id();
    }));
    auto const cancelled = scheduler.schedule(5ms, [&] { cancelledFired = true; });
    scheduler.cancel(cancelled);

    auto const deadline = std::chrono::steady_clock::now() + 2s;
    while (!fired && std::chrono::steady_clock::now() < deadline) {
        static_cast<void>(loop.loop().runOnce(5ms));
    }
    static_cast<void>(loop.loop().runOnce(20ms));
    CHECK(fired);
    CHECK(where == std::this_thread::get_id());
    CHECK_FALSE(cancelledFired);
}

TEST_CASE("saturatingDeadline: a deadline at or past the clock's range is its end, one inside it is exact",
          "[timeout_scheduler]") {
    using morph::async::detail::saturatingDeadline;
    using Nanos = std::chrono::time_point<std::chrono::steady_clock, std::chrono::nanoseconds>;
    using Seconds = std::chrono::time_point<std::chrono::steady_clock, std::chrono::seconds>;
    constexpr std::int64_t kMaxNanos = INT64_MAX;  // 9223372036854775807

    Nanos const epoch{};
    CHECK(saturatingDeadline(epoch, std::chrono::milliseconds::max()) == Nanos::max());
    CHECK(saturatingDeadline(epoch, std::chrono::years{300}) == Nanos::max());
    CHECK(saturatingDeadline(epoch, std::chrono::years{200}).time_since_epoch().count() == 6311390400000000000);
    CHECK(saturatingDeadline(epoch, std::chrono::milliseconds{1500}).time_since_epoch().count() == 1500000000);

    // 5 ms of room left: one below the bound is exact, the bound and one past it are the end of the range.
    Nanos const late{std::chrono::nanoseconds{kMaxNanos - 5000000}};
    CHECK(saturatingDeadline(late, std::chrono::milliseconds{4}).time_since_epoch().count() == kMaxNanos - 1000000);
    CHECK(saturatingDeadline(late, std::chrono::milliseconds{5}) == Nanos::max());
    CHECK(saturatingDeadline(late, std::chrono::milliseconds{6}) == Nanos::max());

    CHECK(saturatingDeadline(epoch, std::chrono::milliseconds::min()) == Nanos::min());
    CHECK(saturatingDeadline(epoch, std::chrono::milliseconds{-3}).time_since_epoch().count() == -3000000);

    // Before the epoch the bounds trade places: 5 ms of room is left below, and the whole range above.
    constexpr std::int64_t kMinNanos = INT64_MIN;  // -9223372036854775808
    Nanos const early{std::chrono::nanoseconds{kMinNanos + 5000000}};
    CHECK(saturatingDeadline(early, std::chrono::milliseconds{-4}).time_since_epoch().count() == kMinNanos + 1000000);
    CHECK(saturatingDeadline(early, std::chrono::milliseconds{-5}) == Nanos::min());
    CHECK(saturatingDeadline(early, std::chrono::milliseconds{-6}) == Nanos::min());
    CHECK(saturatingDeadline(early, std::chrono::milliseconds{1500}).time_since_epoch().count() ==
          kMinNanos + 1505000000);
    CHECK(saturatingDeadline(early, std::chrono::milliseconds::max()) == Nanos::max());

    // A delay finer than the clock: the clock's unit is the coarser, and the sum is truncated to it.
    Seconds const coarse{};
    CHECK(saturatingDeadline(coarse, std::chrono::nanoseconds::max()).time_since_epoch().count() == 9223372036);
    CHECK(saturatingDeadline(coarse, std::chrono::nanoseconds::min()).time_since_epoch().count() == -9223372036);
    CHECK(saturatingDeadline(Seconds::min() + std::chrono::seconds{1}, std::chrono::nanoseconds{-1500000000}) ==
          Seconds::min());
    CHECK(saturatingDeadline(Seconds::max() - std::chrono::seconds{1}, std::chrono::nanoseconds{1500000000}) ==
          Seconds::max());
}

TEST_CASE("TimeoutScheduler: a delay past the clock's range never fires", "[timeout_scheduler]") {
    TimeoutScheduler scheduler;
    std::atomic<int> fired{0};
    scheduler.schedule(std::chrono::milliseconds::max(), [&fired] { fired.fetch_add(1); });
    scheduler.schedule(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::years{300}),
                       [&fired] { fired.fetch_add(1); });
    // A control that does fire, scheduled after them: once it has, the two before it were armed and are not due.
    std::atomic<bool> control{false};
    scheduler.schedule(20ms, [&control] { control = true; });
    REQUIRE(waitFor([&] { return control.load(); }));
    std::this_thread::sleep_for(50ms);
    CHECK(fired.load() == 0);
}

// Mutation: read the loop before `closed` in the queued cancel (AddressSanitizer reports the freed `IoLoop`).
TEST_CASE("TimeoutScheduler: a cancel queued behind the one that drops the last reference touches nothing",
          "[timeout_scheduler]") {
    auto scheduler = std::make_shared<TimeoutScheduler>();
    std::weak_ptr<TimeoutScheduler> const alive{scheduler};
    std::atomic<bool> blocked{false};
    std::atomic<bool> go{false};
    scheduler->schedule(0ms, [&] {
        blocked = true;
        static_cast<void>(waitFor([&] { return go.load(); }));
    });
    REQUIRE(waitFor([&] { return blocked.load(); }));
    // The armed entry holds the scheduler; both cancels are queued on the loop it owns before either runs.
    auto const held = scheduler->schedule(std::chrono::hours{1}, [scheduler] { static_cast<void>(scheduler.get()); });
    auto const other = scheduler->schedule(std::chrono::hours{1}, [] {});
    scheduler->cancel(held);
    scheduler->cancel(other);
    scheduler.reset();
    go = true;
    CHECK(waitFor([&] { return alive.expired(); }));
}
