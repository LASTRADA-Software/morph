// SPDX-License-Identifier: Apache-2.0
//
// The model side of docs/spec/core/coroutines.md: an action handler returning
// core::async::Task<R>, driven on its model's strand by LocalBackend and by
// RemoteServer, one action at a time.

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/async/AsyncQueue.hpp>
#include <core/async/Cancellation.hpp>
#include <core/async/DetachedTask.hpp>
#include <core/async/ExecutorContext.hpp>
#include <core/async/IExecutor.hpp>
#include <core/async/ResumeOn.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <coroutine>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <future>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/callback_scope.hpp>
#include <morph/core/coroutine.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/journal/action_log.hpp>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "test_support.hpp"

using namespace std::chrono_literals;

// A named namespace, not an anonymous one: ActionDispatcher::registerAction
// files each action's schema, and glaze's reflection cannot name a type with
// internal linkage under MSVC (C7631).
namespace coro_test {

/// @return Whether @p error holds an `Error`.
template <typename Error>
[[nodiscard]] bool holds(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const Error&) {
        return true;
    } catch (...) {
        return false;
    }
}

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

// ── A model with an ordinary handler, for a Task handler to await ────────────
struct CoroLookup {
    int x = 0;
};

struct CoroSourceModel {
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    int execute(const CoroLookup& lookup) { return lookup.x * 10; }
};

// ── The model under test: every handler is a coroutine ───────────────────────
struct CoroModel;
struct CoroDouble {
    int x = 0;
};
struct CoroAwaitOther {
    int x = 0;
};
struct CoroHold {
    int tag = 0;
};
struct CoroLog {
    int tag = 0;
};
struct CoroThrow {
    bool fail = true;
};
struct CoroSleep {
    int ms = 0;
};
struct CoroTick {
    int ms = 0;
};
struct CoroForeign {
    int tag = 0;
};
struct CoroPop {
    int tag = 0;
};
struct CoroPopBack {
    int tag = 0;
};
struct CoroAway {
    int tag = 0;
};
struct CoroDetach {
    int tag = 0;
};
/// A Task handler's action with a validator: only a positive `x` is ready.
struct CoroValidated {
    int x = 0;
    [[nodiscard]] bool validate() const { return x > 0; }
};
/// A Task handler that completes without suspending.
struct CoroQuick {
    int x = 0;
};
/// A Task handler that is not itself a coroutine: it refuses a non-positive `x` before it makes its Task.
struct CoroEarly {
    int x = 0;
};

}  // namespace coro_test

using coro_test::CoroAwaitOther;
using coro_test::CoroAway;
using coro_test::CoroDetach;
using coro_test::CoroDouble;
using coro_test::CoroEarly;
using coro_test::CoroForeign;
using coro_test::CoroHold;
using coro_test::CoroLog;
using coro_test::CoroLookup;
using coro_test::CoroModel;
using coro_test::CoroPop;
using coro_test::CoroPopBack;
using coro_test::CoroQuick;
using coro_test::CoroSleep;
using coro_test::CoroSourceModel;
using coro_test::CoroThrow;
using coro_test::CoroTick;
using coro_test::CoroValidated;

// Hand-written traits, as the other bridge tests use: the JSON codecs only
// matter on the remote path, and there only for ints.
// A macro because an explicit specialisation cannot be produced by a template.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define CORO_INT_ACTION(ACTION, NAME)                                                             \
    template <>                                                                                   \
    struct morph::model::ActionTraits<ACTION> {                                                   \
        using Result = int;                                                                       \
        static constexpr std::string_view typeId() { return NAME; }                               \
        static std::string toJson(const ACTION&) { return "{}"; }                                 \
        static ACTION fromJson(std::string_view) { return {}; }                                   \
        static std::string resultToJson(const int& result) { return std::to_string(result); }     \
        static int resultFromJson(std::string_view json) { return std::stoi(std::string{json}); } \
    };

CORO_INT_ACTION(CoroLookup, "Coro_Lookup")
CORO_INT_ACTION(CoroDouble, "Coro_Double")
CORO_INT_ACTION(CoroAwaitOther, "Coro_AwaitOther")
CORO_INT_ACTION(CoroHold, "Coro_Hold")
CORO_INT_ACTION(CoroLog, "Coro_Log")
CORO_INT_ACTION(CoroThrow, "Coro_Throw")
CORO_INT_ACTION(CoroSleep, "Coro_Sleep")
CORO_INT_ACTION(CoroTick, "Coro_Tick")
CORO_INT_ACTION(CoroForeign, "Coro_Foreign")
CORO_INT_ACTION(CoroPop, "Coro_Pop")
CORO_INT_ACTION(CoroPopBack, "Coro_PopBack")
CORO_INT_ACTION(CoroAway, "Coro_Away")
CORO_INT_ACTION(CoroDetach, "Coro_Detach")
CORO_INT_ACTION(CoroValidated, "Coro_Validated")
CORO_INT_ACTION(CoroQuick, "Coro_Quick")
CORO_INT_ACTION(CoroEarly, "Coro_Early")
#undef CORO_INT_ACTION

template <>
struct morph::model::ModelTraits<CoroSourceModel> {
    static constexpr std::string_view typeId() { return "Coro_SourceModel"; }
};
template <>
struct morph::model::ModelTraits<CoroModel> {
    static constexpr std::string_view typeId() { return "Coro_Model"; }
};

namespace coro_test {

/// What the handlers report back, shared with the test body. The model is
/// default-constructed by the bridge, so it reaches this through a global.
struct CoroProbe {
    std::mutex mtx;
    std::vector<std::string> order;
    std::vector<bool> onOwnStrand;
    std::vector<std::thread::id> threads;
    // Reaches another model's handler: a call the bridge's owner makes, so a
    // handler on a strand asks the owner to make it and awaits the answer.
    std::function<morph::async::Completion<int>(int)> lookup;
    std::optional<morph::async::Completion<int>::Promise> release;
    std::optional<morph::async::Completion<int>> held;
    std::atomic<bool> holdCancelled{false};
    std::atomic<bool> holdFinished{false};
    std::atomic<int> ticks{0};
    /// A core-cpp queue, whose consumer resumes on the executor it parked on.
    std::unique_ptr<core::async::AsyncQueue<int>> queue;
    /// Where `CoroAway` goes: an executor that is not the model's strand.
    core::async::IExecutor* away = nullptr;
    /// What the chain `CoroDetach` starts popped, once it has.
    std::atomic<int> detached{0};
    std::atomic<std::thread::id> popThread;
    std::atomic<std::thread::id> logThread;

    void note(std::string entry) {
        std::scoped_lock const lock{mtx};
        order.push_back(std::move(entry));
    }
    void noteStrand(bool own) {
        std::scoped_lock const lock{mtx};
        onOwnStrand.push_back(own);
        threads.push_back(std::this_thread::get_id());
    }
};

/// A coroutine type from outside core::async: its promise carries no stop
/// token, so a morph awaiter inside it cannot observe a stop.
struct Unstoppable {
    struct promise_type {
        std::coroutine_handle<> continuation;

        Unstoppable get_return_object() noexcept {
            return Unstoppable{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        [[nodiscard]] std::suspend_always initial_suspend() const noexcept { return {}; }
        struct Final {
            [[nodiscard]] bool await_ready() const noexcept { return false; }
            [[nodiscard]] std::coroutine_handle<> await_suspend(
                std::coroutine_handle<promise_type> self) const noexcept {
                return self.promise().continuation;
            }
            void await_resume() const noexcept {}
        };
        [[nodiscard]] Final final_suspend() const noexcept { return {}; }
        void return_void() const noexcept {}
        [[noreturn]] void unhandled_exception() const noexcept { std::terminate(); }
    };

    explicit Unstoppable(std::coroutine_handle<promise_type> handle) noexcept : _handle{handle} {}
    Unstoppable(const Unstoppable&) = delete;
    Unstoppable& operator=(const Unstoppable&) = delete;
    Unstoppable(Unstoppable&& other) noexcept : _handle{std::exchange(other._handle, {})} {}
    Unstoppable& operator=(Unstoppable&&) = delete;
    ~Unstoppable() {
        if (_handle) {
            _handle.destroy();
        }
    }

    [[nodiscard]] bool await_ready() const noexcept { return false; }
    [[nodiscard]] std::coroutine_handle<> await_suspend(std::coroutine_handle<> continuation) const noexcept {
        _handle.promise().continuation = continuation;
        return _handle;
    }
    void await_resume() const noexcept {}

private:
    std::coroutine_handle<promise_type> _handle;
};

namespace {

CoroProbe& probe() {
    static CoroProbe instance;
    return instance;
}

}  // namespace

namespace {

/// The executor a Task handler runs in: its resumer, on its model's strand.
::core::async::IExecutor* strandContext() {
    auto* context = core::async::currentExecutor();
    return dynamic_cast<morph::exec::detail::TaskResumer*>(context) != nullptr ? context : nullptr;
}

}  // namespace

struct CoroModel {
    // NOLINTBEGIN(readability-convert-member-functions-to-static)
    core::async::Task<int> execute(CoroDouble action) {
        auto* const strand = strandContext();
        probe().noteStrand(strand != nullptr);
        co_await morph::async::delay(scheduler(), 5ms);
        probe().noteStrand(strand != nullptr && core::async::currentExecutor() == strand);
        co_return action.x * 2;
    }

    core::async::Task<int> execute(CoroAwaitOther action) {
        auto* const strand = strandContext();
        probe().noteStrand(strand != nullptr);
        auto pending = probe().lookup(action.x);
        int const looked = co_await std::move(pending);
        // The other model's completion is delivered on its handler's executor;
        // this handler must still resume on its own strand.
        probe().noteStrand(strand != nullptr && core::async::currentExecutor() == strand);
        co_return looked + 1;
    }

    core::async::Task<int> execute(CoroHold action) {
        probe().note("hold-start");
        try {
            auto pending = std::move(*probe().held);
            int const value = co_await std::move(pending);
            probe().note("hold-end");
            probe().holdFinished = true;
            co_return value + action.tag;
        } catch (const core::async::OperationCancelled&) {
            probe().holdCancelled = true;
            probe().holdFinished = true;
            throw;
        }
    }

    core::async::Task<int> execute(CoroValidated action) { co_return action.x; }

    core::async::Task<int> execute(CoroQuick action) { co_return action.x + 1; }

    int execute(const CoroLog& action) {
        probe().logThread = std::this_thread::get_id();
        probe().note("log-" + std::to_string(action.tag));
        return action.tag;
    }

    // Awaits a core-cpp queue, which resumes it on the executor it parked on:
    // its strand, though the push comes from another thread.
    core::async::Task<int> execute(CoroPopBack action) {
        auto* const strand = strandContext();
        probe().note("popback-start");
        auto const item = co_await probe().queue->pop();
        probe().noteStrand(strand != nullptr && core::async::currentExecutor() == strand);
        co_return item.value_or(0) + action.tag;
    }

    // Starts a chain nobody owns that parks on a core-cpp queue, and returns:
    // the chain comes back through this handler's resumer, with its claim.
    core::async::Task<int> execute(CoroDetach action) {
        [](core::async::AsyncQueue<int>* queue) -> core::async::DetachedTask {
            auto const item = co_await queue->pop();
            probe().detached = item.value_or(-1);
        }(probe().queue.get());
        co_return action.tag;
    }

    // Leaves its strand for another executor, and ends there.
    core::async::Task<int> execute(CoroAway action) {
        probe().note("away-start");
        co_await core::async::ResumeOn{*probe().away};
        probe().popThread = std::this_thread::get_id();
        probe().note("away-end");
        co_return action.tag;
    }

    // Parks on a core-cpp queue, which resumes it through its strand -- a stop
    // included.
    core::async::Task<int> execute(CoroPop action) {
        probe().note("pop-start");
        try {
            auto const item = co_await probe().queue->pop();
            probe().note("pop-end");
            co_return item.value_or(0) + action.tag;
        } catch (const core::async::OperationCancelled&) {
            probe().popThread = std::this_thread::get_id();
            probe().noteStrand(strandContext() != nullptr);
            probe().note("pop-cancelled");
            probe().holdCancelled = true;
            probe().holdFinished = true;
            throw;
        }
    }

    core::async::Task<int> execute(CoroSleep action) {
        probe().note("sleep-start");
        try {
            co_await morph::async::delay(scheduler(), std::chrono::milliseconds{action.ms});
        } catch (const core::async::OperationCancelled&) {
            probe().note("sleep-cancelled");
            probe().holdCancelled = true;
            probe().holdFinished = true;
            throw;
        }
        probe().note("sleep-end");
        probe().holdFinished = true;
        co_return action.ms;
    }

    // Awaits the held completion from inside a coroutine that cannot see a stop.
    core::async::Task<int> execute(CoroForeign action) {
        probe().note("foreign-start");
        auto inner = [](morph::async::Completion<int> pending) -> Unstoppable {
            int const value = co_await std::move(pending);
            static_cast<void>(value);
        }(std::move(*probe().held));
        co_await std::move(inner);
        probe().note("foreign-end");
        probe().holdFinished = true;
        co_return action.tag;
    }

    // Ticks until it is stopped: a handler that only a stop can end.
    core::async::Task<int> execute(CoroTick action) {
        probe().note("tick-start");
        int ticks = 0;
        try {
            while (ticks < 1'000'000) {
                co_await morph::async::delay(scheduler(), std::chrono::milliseconds{action.ms});
                ++ticks;
                probe().ticks = ticks;
            }
        } catch (const core::async::OperationCancelled&) {
            probe().note("tick-cancelled");
            probe().holdCancelled = true;
            probe().holdFinished = true;
            throw;
        }
        co_return ticks;
    }

    // NOLINTNEXTLINE(readability-convert-member-functions-to-static): a handler is a member, as the bridge calls it.
    core::async::Task<int> execute(CoroEarly action) {
        if (action.x <= 0) {
            throw std::invalid_argument{"refused before the task"};
        }
        return valueTask(action.x);
    }
    static core::async::Task<int> valueTask(int value) { co_return value; }

    core::async::Task<int> execute(CoroThrow action) {
        co_await morph::async::delay(scheduler(), 1ms);
        // Conditional, so the coroutine still ends in a co_return: MSVC
        // reports one that ends in a throw as returning no value (C4033).
        if (action.fail) {
            throw std::runtime_error{"handler failed after a suspension"};
        }
        co_return 0;
    }
    // NOLINTEND(readability-convert-member-functions-to-static)

    static morph::async::detail::TimeoutScheduler& scheduler();
};

/// Owns the scheduler CoroModel's handlers delay on, for one test, and destroys
/// it -- joining its thread -- when the test ends. It is not a function-local
/// static: one that outlived its test kept its thread for the rest of the run,
/// and every later fork() child (the registration-phase tests fork) inherited
/// the thread's state without the thread, which Valgrind reports as definitely
/// lost and turns into the child's exit status.
class SchedulerScope {
public:
    SchedulerScope() { current = &_scheduler; }
    SchedulerScope(const SchedulerScope&) = delete;
    SchedulerScope& operator=(const SchedulerScope&) = delete;
    SchedulerScope(SchedulerScope&&) = delete;
    SchedulerScope& operator=(SchedulerScope&&) = delete;
    ~SchedulerScope() { current = nullptr; }

    static inline morph::async::detail::TimeoutScheduler* current = nullptr;

private:
    morph::async::detail::TimeoutScheduler _scheduler;
};

morph::async::detail::TimeoutScheduler& CoroModel::scheduler() {
    if (SchedulerScope::current == nullptr) {
        throw std::logic_error{"a CoroModel handler delayed in a test that declares no SchedulerScope"};
    }
    return *SchedulerScope::current;
}

namespace {

/// Arms `probe().held` with a completion the test settles through `release`.
void armHold(morph::exec::IExecutor* exec) {
    auto [completion, promise] = morph::async::Completion<int>::makeSettleable(exec);
    probe().held.emplace(std::move(completion));
    probe().release.emplace(std::move(promise));
    probe().holdCancelled = false;
    probe().holdFinished = false;
    probe().ticks = 0;
    probe().detached = 0;
    probe().popThread = std::thread::id{};
    probe().logThread = std::thread::id{};
    std::scoped_lock const lock{probe().mtx};
    probe().order.clear();
    probe().onOwnStrand.clear();
    probe().threads.clear();
}

}  // namespace

}  // namespace coro_test

using coro_test::armHold;
using coro_test::holds;
using coro_test::probe;
using coro_test::pumpUntil;

static_assert(morph::model::isTaskHandler<decltype(std::declval<CoroModel&>().execute(CoroDouble{}))>);
static_assert(!morph::model::isTaskHandler<decltype(std::declval<CoroModel&>().execute(CoroLog{}))>);
static_assert(std::is_same_v<morph::model::HandlerResultT<core::async::Task<int>>, int>);

TEST_CASE("a Task handler's result reaches the client, and every resumption runs on the model's strand",
          "[coroutine][model]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    std::optional<int> result;
    handler.execute(CoroDouble{.x = 21})
        .then([&](int value) { result = value; })
        .onError([](const std::exception_ptr&) {});

    REQUIRE(pumpUntil(exec, [&] { return result.has_value(); }));
    REQUIRE(*result == 42);

    // The delay fires on the scheduler's thread; the step after it must not
    // run there, nor on this one, which only delivers the result.
    std::atomic<std::thread::id> timerThread{};
    std::atomic<bool> timerRan{false};
    CoroModel::scheduler().schedule(0ms, [&] {
        timerThread = std::this_thread::get_id();
        timerRan = true;
    });
    REQUIRE(pumpUntil(exec, [&] { return timerRan.load(); }));

    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().onOwnStrand == std::vector<bool>{true, true});
    REQUIRE(probe().threads.size() == 2);
    REQUIRE(probe().threads[1] != timerThread.load());
    REQUIRE(probe().threads[1] != std::this_thread::get_id());
}

namespace coro_test {

/// A step of a coroutine that hops through @p executor before running.
struct Hop {
    ::core::async::IExecutor* executor;
    [[nodiscard]] constexpr bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> awaiting) const { executor->submit(awaiting); }
    void await_resume() const noexcept {}
};

/// Counts how many tasks are inside a critical section at once.
struct Overlap {
    std::atomic<int> active{0};
    std::atomic<int> overlaps{0};

    /// Holds the section for 200 us. It spins rather than sleeps: Windows rounds
    /// a sleep up to its timer resolution, up to 15.6 ms, which made the 250
    /// serial steps of the test below outlast the default wait budget on CI.
    void step() {
        if (active.fetch_add(1) != 0) {
            overlaps.fetch_add(1);
        }
        auto const until = std::chrono::steady_clock::now() + std::chrono::microseconds{200};
        while (std::chrono::steady_clock::now() < until) {
            std::this_thread::yield();
        }
        active.fetch_sub(1);
    }
};

namespace {

::core::async::Task<void> hopSteps(::core::async::IExecutor* executor, Overlap* overlap, int count,
                                   std::atomic<bool>* done) {
    for (int step = 0; step < count; ++step) {
        co_await Hop{executor};
        overlap->step();
    }
    *done = true;
}

}  // namespace

}  // namespace coro_test

TEST_CASE("TaskResumer resumes a coroutine as one of its strand's tasks, never beside them",
          "[coroutine][model][strand]") {
    morph::exec::ThreadPoolExecutor pool{4};
    auto const strands = std::make_shared<morph::exec::detail::ModelStrands>(pool);
    morph::exec::detail::ModelId const key{7};
    auto executor = std::make_shared<morph::exec::detail::TaskResumer>(strands, key, morph::session::Context{});

    coro_test::Overlap overlap;
    std::atomic<bool> done{false};
    std::atomic<int> posted{0};
    morph::async::spawn(pool, coro_test::hopSteps(executor.get(), &overlap, 50, &done));
    // Other tasks on the same strand, interleaved with the coroutine's steps
    // on a pool of four: a step resumed anywhere but on the strand overlaps
    // one of them.
    for (int task = 0; task < 200; ++task) {
        strands->post(key, [&] {
            overlap.step();
            posted.fetch_add(1);
        });
    }

    REQUIRE(morph::testing::waitUntil([&] { return done.load() && posted.load() == 200; }));
    REQUIRE(overlap.overlaps.load() == 0);
    strands->close();
}

TEST_CASE("a Task handler can await another model's execute and comes back to its own strand", "[coroutine][model]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroSourceModel> source{bridge, &exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);
    probe().lookup = [&exec, &source](int x) {
        auto [pending, promise] = morph::async::Completion<int>::makeSettleable(&exec);
        exec.post([&source, x, kept = std::make_shared<morph::async::Completion<int>::Promise>(std::move(promise))] {
            source.execute(CoroLookup{.x = x})
                .then([kept](int value) { kept->resolve(value); })
                .onError([kept](const std::exception_ptr& err) { kept->reject(err); });
        });
        return std::move(pending);
    };

    std::optional<int> result;
    handler.execute(CoroAwaitOther{.x = 4})
        .then([&](int value) { result = value; })
        .onError([](const std::exception_ptr&) {});

    REQUIRE(pumpUntil(exec, [&] { return result.has_value(); }));
    REQUIRE(*result == 41);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().onOwnStrand == std::vector<bool>{true, true});
}

TEST_CASE("the next action on a model starts only once a suspended Task handler has completed", "[coroutine][model]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    std::optional<int> held;
    std::optional<int> logged;
    handler.execute(CoroHold{.tag = 1}).then([&](int value) { held = value; }).onError([](const std::exception_ptr&) {
    });
    handler.execute(CoroLog{.tag = 2}).then([&](int value) { logged = value; }).onError([](const std::exception_ptr&) {
    });

    // The first handler is suspended on a completion nobody has settled; the
    // second action must still be waiting behind it.
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));
    exec.runFor(50ms);
    {
        std::scoped_lock const lock{probe().mtx};
        REQUIRE(probe().order == std::vector<std::string>{"hold-start"});
    }
    REQUIRE_FALSE(logged.has_value());

    probe().release->resolve(100);

    REQUIRE(pumpUntil(exec, [&] { return held.has_value() && logged.has_value(); }));
    REQUIRE(*held == 101);
    REQUIRE(*logged == 2);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"hold-start", "hold-end", "log-2"});
}

TEST_CASE("an execute deadline cancels a suspended Task handler and rejects with ClientTimeoutError",
          "[coroutine][model]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    bridge.setExecuteDeadline(50ms);
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    bool timedOut = false;
    handler.execute(CoroHold{.tag = 1}).onError([&](const std::exception_ptr& error) {
        timedOut = holds<morph::backend::ClientTimeoutError>(error);
    });

    REQUIRE(pumpUntil(exec, [&] { return timedOut && probe().holdFinished.load(); }));
    REQUIRE(probe().holdCancelled.load());

    // The gate was released: the next action on the model runs.
    std::optional<int> logged;
    handler.execute(CoroLog{.tag = 3}).then([&](int value) { logged = value; }).onError([](const std::exception_ptr&) {
    });
    REQUIRE(pumpUntil(exec, [&] { return logged.has_value(); }));
}

namespace coro_test {

namespace {

/// Switches @p bridge to a fresh LocalBackend over @p pool, on the owner, as
/// every Bridge verb is. The outgoing LocalBackend drains its strands before
/// this returns; a drain that never ends is caught by ctest's timeout.
void switchWithin(morph::bridge::Bridge& bridge, morph::exec::IExecutor& pool) {
    bridge.switchBackend(std::make_unique<morph::backend::LocalBackend>(pool));
}

}  // namespace

/// Records that a call failed because its backend was switched away.
struct SwitchedFlag {
    std::atomic<bool> seen{false};

    auto handler() {
        return [this](const std::exception_ptr& error) {
            if (holds<morph::backend::BackendChangedError>(error)) {
                seen = true;
            }
        };
    }
};

}  // namespace coro_test

// A backend switch fails every pending call and destroys the outgoing
// LocalBackend. Its destructor stops every Task handler it started, lets their
// cancelled resumptions and its queued work drain on the strand, and only then
// closes the strand to them.
TEST_CASE("a backend switch stops a Task handler suspended on a completion", "[coroutine][model][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    coro_test::SwitchedFlag switched;
    handler.execute(CoroHold{.tag = 1}).then([](int) {}).onError(switched.handler());
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(exec, [&] { return switched.seen.load() && probe().holdFinished.load(); }));
    REQUIRE(probe().holdCancelled.load());

    // The await was withdrawn: settling the completion now reaches nothing.
    probe().release->resolve(100);
    exec.runFor(20ms);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"hold-start"});
}

TEST_CASE("a backend switch stops a Task handler suspended on a delay", "[coroutine][model][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    coro_test::SwitchedFlag switched;
    handler.execute(CoroSleep{.ms = 60'000}).then([](int) {}).onError(switched.handler());
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(exec, [&] { return switched.seen.load() && probe().holdFinished.load(); }));
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"sleep-start", "sleep-cancelled"});
}

TEST_CASE("a backend switch stops a Task handler that loops on delay", "[coroutine][model][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    coro_test::SwitchedFlag switched;
    handler.execute(CoroTick{.ms = 2}).then([](int) {}).onError(switched.handler());
    REQUIRE(pumpUntil(exec, [&] { return probe().ticks.load() >= 3; }));

    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(exec, [&] { return switched.seen.load() && probe().holdFinished.load(); }));
    REQUIRE(probe().holdCancelled.load());
    // Stopped for good: no tick after the cancellation.
    int const ticksAtStop = probe().ticks.load();
    exec.runFor(30ms);
    REQUIRE(probe().ticks.load() == ticksAtStop);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"tick-start", "tick-cancelled"});
}

// A continuation attached through a CallbackScope links the scope's stop to
// the call: once the scope stops, nobody is left to receive the result, so
// the Task handler producing it is stopped as well.
TEST_CASE("requestStop on the scope a Task handler's continuation is gated by stops the handler",
          "[coroutine][model][cancel]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    morph::async::CallbackScope const scope;
    bool delivered = false;
    handler.execute(CoroSleep{.ms = 60'000}).then(scope.token(), [&](const int&) { delivered = true; });
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    scope.requestStop();
    REQUIRE(pumpUntil(exec, [&] { return probe().holdFinished.load(); }));
    REQUIRE_FALSE(delivered);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"sleep-start", "sleep-cancelled"});
}

TEST_CASE("cancelPending on a LocalBackend that stays alive stops its running Task handlers",
          "[coroutine][model][cancel]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    auto backend = std::make_unique<morph::backend::LocalBackend>(pool);
    auto* local = backend.get();
    morph::bridge::Bridge bridge{std::move(backend), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    bool rejected = false;
    handler.execute(CoroSleep{.ms = 60'000}).then([](int) {}).onError([&](const std::exception_ptr& error) {
        rejected = holds<morph::backend::DisconnectedError>(error);
    });
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    local->cancelPending(std::make_exception_ptr(morph::backend::DisconnectedError{}));
    REQUIRE(pumpUntil(exec, [&] { return rejected && probe().holdFinished.load(); }));
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"sleep-start", "sleep-cancelled"});
}

// The stopped handler settles its own call with `OperationCancelled`, from its
// strand. With the strand inline, that settle happens inside `request_stop()`
// itself, so this pins the order `cancelPending` must keep: the caller is
// answered with the error it was given, never with the stop it caused.
TEST_CASE("cancelPending answers a running Task handler's caller with its error and not with the stop",
          "[coroutine][model][cancel]") {
    coro_test::SchedulerScope const timers;
    morph::testing::InlineExecutor pool;
    morph::exec::MainThreadExecutor exec;
    auto backend = std::make_unique<morph::backend::LocalBackend>(pool);
    auto* local = backend.get();
    morph::bridge::Bridge bridge{std::move(backend), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    std::exception_ptr answered;
    handler.execute(CoroSleep{.ms = 60'000}).then([](int) {}).onError([&](const std::exception_ptr& error) {
        answered = error;
    });
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    local->cancelPending(std::make_exception_ptr(morph::backend::DisconnectedError{}));
    REQUIRE(pumpUntil(exec, [&] { return answered != nullptr && probe().holdFinished.load(); }));
    CHECK(holds<morph::backend::DisconnectedError>(answered));
    CHECK_FALSE(holds<core::async::OperationCancelled>(answered));
}

TEST_CASE("an action queued behind a suspended Task handler does not run once a backend switch failed it",
          "[coroutine][model][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    auto const overlapsBefore = morph::model::detail::ActionGate::overlapsObserved();
    coro_test::SwitchedFlag holdSwitched;
    coro_test::SwitchedFlag logSwitched;
    handler.execute(CoroHold{.tag = 1}).then([](int) {}).onError(holdSwitched.handler());
    handler.execute(CoroLog{.tag = 2}).then([](int) {}).onError(logSwitched.handler());
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(exec, [&] { return holdSwitched.seen.load() && logSwitched.seen.load(); }));

    // Whatever settles the held completion now, the queued action stays unrun.
    probe().release->resolve(100);
    REQUIRE(pumpUntil(exec, [&] { return probe().holdFinished.load(); }));
    exec.runFor(20ms);
    REQUIRE(morph::model::detail::ActionGate::overlapsObserved() == overlapsBefore);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"hold-start"});
}

// The one handler a stop cannot end: it is suspended in an awaitable that
// ignores stops. It outlives the strand, and resumes inline, not into it.
TEST_CASE("a handler that ignores the stop resumes inline once its backend is gone", "[coroutine][model][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);
    auto const overlapsBefore = morph::model::detail::ActionGate::overlapsObserved();

    coro_test::SwitchedFlag switched;
    handler.execute(CoroForeign{.tag = 1}).then([](int) {}).onError(switched.handler());
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(exec, [&] { return switched.seen.load(); }));
    REQUIRE_FALSE(probe().holdFinished.load());

    // Settles on `exec`: the resumption runs here, with the strand gone.
    probe().release->resolve(100);
    REQUIRE(pumpUntil(exec, [&] { return probe().holdFinished.load(); }));
    REQUIRE(morph::model::detail::ActionGate::overlapsObserved() == overlapsBefore);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"foreign-start", "foreign-end"});
}

// A core-cpp awaiter resumes a stopped handler on its own executor, not the
// strand. The handler finishes there, but what follows -- leaving the gate and
// starting the next action -- must still happen on the strand.
TEST_CASE("an execute deadline stops a handler parked on a core-cpp queue, which unwinds on its strand",
          "[coroutine][model][foreign]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    core::async::ThreadPoolExecutor foreign{1};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    bridge.setExecuteDeadline(50ms);
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);
    probe().queue = std::make_unique<core::async::AsyncQueue<int>>(foreign, core::async::AsyncQueueOptions{});
    auto const overlapsBefore = morph::model::detail::ActionGate::overlapsObserved();

    handler.execute(CoroPop{}).then([](int) {}).onError([](const std::exception_ptr&) {});
    handler.execute(CoroLog{.tag = 5}).then([](int) {}).onError([](const std::exception_ptr&) {});

    // The deadline stops the pop; the queued action then runs.
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return probe().order.size() == 3;
    }));
    {
        std::scoped_lock const lock{probe().mtx};
        REQUIRE(probe().order == std::vector<std::string>{"pop-start", "pop-cancelled", "log-5"});
        // The stop came from the deadline's thread; the handler still unwound
        // on its strand, not on the queue's executor.
        REQUIRE(probe().onOwnStrand == std::vector<bool>{true});
    }
    REQUIRE(morph::model::detail::ActionGate::overlapsObserved() == overlapsBefore);
    probe().queue.reset();
}

TEST_CASE("the next action starts on the strand after a handler ended on another executor",
          "[coroutine][model][foreign]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    core::async::ThreadPoolExecutor foreign{1};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);
    probe().away = &foreign;
    auto const overlapsBefore = morph::model::detail::ActionGate::overlapsObserved();

    handler.execute(CoroAway{.tag = 1}).then([](int) {}).onError([](const std::exception_ptr&) {});
    handler.execute(CoroLog{.tag = 5}).then([](int) {}).onError([](const std::exception_ptr&) {});

    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return probe().order.size() == 3;
    }));
    {
        std::scoped_lock const lock{probe().mtx};
        REQUIRE(probe().order == std::vector<std::string>{"away-start", "away-end", "log-5"});
    }
    // The handler ended on the foreign executor; the action after it did not.
    REQUIRE(probe().popThread.load() != std::thread::id{});
    REQUIRE(probe().logThread.load() != probe().popThread.load());
    REQUIRE(morph::model::detail::ActionGate::overlapsObserved() == overlapsBefore);
    probe().away = nullptr;
}

TEST_CASE("a backend switch stops a handler parked on a core-cpp queue, and skips the action behind it",
          "[coroutine][model][foreign][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    core::async::ThreadPoolExecutor foreign{1};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);
    probe().queue = std::make_unique<core::async::AsyncQueue<int>>(foreign, core::async::AsyncQueueOptions{});
    auto const overlapsBefore = morph::model::detail::ActionGate::overlapsObserved();

    coro_test::SwitchedFlag popSwitched;
    coro_test::SwitchedFlag logSwitched;
    handler.execute(CoroPop{}).then([](int) {}).onError(popSwitched.handler());
    handler.execute(CoroLog{.tag = 6}).then([](int) {}).onError(logSwitched.handler());
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(
        exec, [&] { return popSwitched.seen.load() && logSwitched.seen.load() && probe().holdFinished.load(); }));
    exec.runFor(20ms);
    REQUIRE(morph::model::detail::ActionGate::overlapsObserved() == overlapsBefore);
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"pop-start", "pop-cancelled"});
    // Resumed through its strand, which the backend drains before it closes.
    REQUIRE(probe().onOwnStrand == std::vector<bool>{true});
    probe().queue.reset();
}

TEST_CASE("a handler that awaits a core-cpp queue comes back to its own strand", "[coroutine][model][foreign]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    core::async::ThreadPoolExecutor foreign{1};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);
    probe().queue = std::make_unique<core::async::AsyncQueue<int>>(foreign, core::async::AsyncQueueOptions{});

    std::optional<int> result;
    handler.execute(CoroPopBack{.tag = 1})
        .then([&](int value) { result = value; })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));
    static_cast<void>(probe().queue->push(41));

    REQUIRE(pumpUntil(exec, [&] { return result.has_value(); }));
    REQUIRE(*result == 42);
    {
        // The push came from this thread; the handler resumed on its strand.
        std::scoped_lock const lock{probe().mtx};
        REQUIRE(probe().onOwnStrand == std::vector<bool>{true});
    }
    probe().queue.reset();
}

TEST_CASE("a detached chain a Task handler starts on a core-cpp queue resumes after the handler has finished",
          "[coroutine][model][foreign]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    core::async::ThreadPoolExecutor foreign{1};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);
    probe().queue = std::make_unique<core::async::AsyncQueue<int>>(foreign, core::async::AsyncQueueOptions{});

    std::optional<int> result;
    handler.execute(CoroDetach{.tag = 3})
        .then([&](int value) { result = value; })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(pumpUntil(exec, [&] { return result.has_value(); }));
    REQUIRE(*result == 3);

    // The push hands the parked chain -- a DetachedTask, whose claim is
    // armed -- to the resumer it parked under. Dropping that claim would free
    // the frame while its handle waits on the strand.
    static_cast<void>(probe().queue->push(41));
    REQUIRE(pumpUntil(exec, [&] { return probe().detached.load() == 41; }));
    probe().queue.reset();
}

TEST_CASE("an exception a Task handler throws after a suspension reaches onError", "[coroutine][model]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    std::string message;
    handler.execute(CoroThrow{}).then([](int) {}).onError([&](const std::exception_ptr& error) {
        try {
            std::rethrow_exception(error);
        } catch (const std::exception& exc) {
            message = exc.what();
        }
    });

    REQUIRE(pumpUntil(exec, [&] { return !message.empty(); }));
    REQUIRE(message == "handler failed after a suspension");
}

TEST_CASE("RemoteServer's executeTimeout stops a suspended Task handler and releases the model",
          "[coroutine][model][remote]") {
    coro_test::SchedulerScope const timers;
    morph::exec::MainThreadExecutor exec;
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<CoroModel>("Coro_Model");
    dispatcher.registerAction<CoroModel, CoroHold>("Coro_Model", "Coro_Hold");
    dispatcher.registerAction<CoroModel, CoroLog>("Coro_Model", "Coro_Log");
    morph::backend::LimitPolicy policy;
    policy.executeTimeout = 50ms;
    morph::backend::ServerConfig serverConfig;
    serverConfig.limits = policy;
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig, dispatcher, registry);
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    bool timedOut = false;
    handler.execute(CoroHold{}).then([](int) {}).onError([&](const std::exception_ptr& error) {
        timedOut = holds<morph::backend::TimeoutError>(error);
    });

    // The held completion is never settled: only the server's timeout can
    // end the handler, and it must, or the model stays gated for good.
    REQUIRE(pumpUntil(exec, [&] { return timedOut && probe().holdFinished.load(); }));
    REQUIRE(probe().holdCancelled.load());

    std::optional<int> logged;
    handler.execute(CoroLog{.tag = 4}).then([&](int value) { logged = value; }).onError([](const std::exception_ptr&) {
    });
    REQUIRE(pumpUntil(exec, [&] { return logged.has_value(); }));
}

TEST_CASE("a Task handler behind RemoteServer replies with its result, and its failures as err",
          "[coroutine][model][remote]") {
    coro_test::SchedulerScope const timers;
    morph::exec::MainThreadExecutor exec;
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<CoroModel>("Coro_Model");
    dispatcher.registerAction<CoroModel, CoroDouble>("Coro_Model", "Coro_Double");
    dispatcher.registerAction<CoroModel, CoroThrow>("Coro_Model", "Coro_Throw");
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, dispatcher, registry);
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    std::optional<int> result;
    std::string message;
    handler.execute(CoroDouble{}).then([&](int value) { result = value; }).onError([](const std::exception_ptr&) {});
    handler.execute(CoroThrow{}).then([](int) {}).onError([&](const std::exception_ptr& error) {
        try {
            std::rethrow_exception(error);
        } catch (const std::exception& exc) {
            message = exc.what();
        }
    });

    // The action decodes to {} on the server, so x == 0.
    REQUIRE(pumpUntil(exec, [&] { return result.has_value() && !message.empty(); }));
    REQUIRE(*result == 0);
    // The handler's own text stays on the server; the client reads a reference to it.
    REQUIRE(message.starts_with("internal error (reference "));
    // A synchronous dispatch of a Task handler is refused rather than blocking.
    auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
    REQUIRE_THROWS_AS(dispatcher.dispatch("Coro_Model", "Coro_Double", *holder, "{}"), std::logic_error);
}

namespace coro_test {
namespace {

/// A sink that refuses to record a success, as test_action_log.cpp's does: an
/// action that committed, and whose entry did not reach the backend.
class SuccessRefusingLog : public morph::journal::IActionLog {
public:
    void append(morph::journal::LogEntry entry) override {
        std::scoped_lock const lock{_mtx};
        _offered.push_back(entry);
        if (entry.outcome == morph::journal::Outcome::Succeeded) {
            throw std::runtime_error{"journal sink unavailable"};
        }
    }
    void flush() override {}
    [[nodiscard]] std::vector<morph::journal::LogEntry> entries(std::string_view /*entityKey*/ = {}) const override {
        return {};
    }

    /// Every entry the framework asked this sink to record, refused ones included.
    [[nodiscard]] std::vector<morph::journal::LogEntry> offered() const {
        std::scoped_lock const lock{_mtx};
        return _offered;
    }

private:
    mutable std::mutex _mtx;
    std::vector<morph::journal::LogEntry> _offered;
};

/// @return The ActionRecordingError @p error holds, or nothing for any other std::exception.
std::optional<morph::model::ActionRecordingError> recordingError(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const morph::model::ActionRecordingError& err) {
        return err;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

}  // namespace
}  // namespace coro_test

TEST_CASE("a Task handler whose success the journal refuses reports ActionRecordingError, not a rejection",
          "[coroutine][model][action_log]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    auto log = std::make_shared<coro_test::SuccessRefusingLog>();
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "Coro_Model";
    binding->modelFactory = [log] {
        auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
        holder->attachActionLog(log, "coro-sink-down");
        return holder;
    };
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec, binding};

    std::exception_ptr failure;
    handler.execute(CoroDouble{.x = 21}).then([](int) {}).onError([&](const std::exception_ptr& error) {
        failure = error;
    });
    REQUIRE(pumpUntil(exec, [&] { return failure != nullptr; }));

    // The Task completed, so the model's mutation committed: the caller is told
    // it ran and was not recorded, with the result the journal never received.
    auto const seen = coro_test::recordingError(failure);
    REQUIRE(seen.has_value());
    REQUIRE(std::string{seen->what()} == "action executed but was not recorded: journal sink unavailable");
    REQUIRE(seen->result() == "42");
    // Offered as a success and refused; never filed as a rejection.
    auto const offered = log->offered();
    REQUIRE(offered.size() == 1);
    REQUIRE(offered.front().outcome == morph::journal::Outcome::Succeeded);
}

TEST_CASE("dispatchAsync reports a Task handler's refused journal append as ActionRecordingError",
          "[coroutine][model][action_log][remote]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const strands = std::make_shared<morph::exec::detail::ModelStrands>(pool);
    morph::exec::detail::ModelId const key{9};
    auto executor = std::make_shared<morph::exec::detail::TaskResumer>(strands, key, morph::session::Context{});
    morph::model::detail::ActionDispatcher dispatcher;
    dispatcher.registerAction<CoroModel, CoroDouble>("Coro_Model", "Coro_Double");
    auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
    auto log = std::make_shared<coro_test::SuccessRefusingLog>();
    holder->attachActionLog(log, "coro-sink-down-remote");

    std::promise<std::exception_ptr> outcome;
    auto settled = outcome.get_future();
    strands->post(key, [&] {
        dispatcher.dispatchAsync(
            "Coro_Model", "Coro_Double", *holder, "{}", executor, core::async::StopToken{},
            [&](const std::string&, const std::exception_ptr& error) { outcome.set_value(error); });
    });
    REQUIRE(settled.wait_for(morph::testing::scaledBudget(5s)) == std::future_status::ready);
    auto const error = settled.get();

    // The wire payload decodes to x == 0, so the committed result is 0.
    auto const seen = coro_test::recordingError(error);
    REQUIRE(seen.has_value());
    REQUIRE(seen->cause() == "journal sink unavailable");
    REQUIRE(seen->result() == "0");
    auto const offered = log->offered();
    REQUIRE(offered.size() == 1);
    REQUIRE(offered.front().outcome == morph::journal::Outcome::Succeeded);
    strands->close();
}

// Mutation: let the call that makes the Task share the guard's try, which journals nothing -> no entry on either path.
TEST_CASE("a Task handler that refuses before it makes its Task is journaled as failed, as one whose Task throws is",
          "[coroutine][model][action_log]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    auto log = std::make_shared<coro_test::SuccessRefusingLog>();

    SECTION("on a bridge's local backend") {
        morph::exec::MainThreadExecutor exec;
        morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
        auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
        binding->typeId = "Coro_Model";
        binding->modelFactory = [log] {
            auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
            holder->attachActionLog(log, "coro-early");
            return holder;
        };
        morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec, binding};
        std::exception_ptr failure;
        handler.execute(CoroEarly{}).then([](int) {}).onError([&](const std::exception_ptr& error) {
            failure = error;
        });
        REQUIRE(pumpUntil(exec, [&] { return failure != nullptr; }));
        CHECK(holds<std::invalid_argument>(failure));
    }

    SECTION("through dispatchAsync, as a server runs it") {
        auto const strands = std::make_shared<morph::exec::detail::ModelStrands>(pool);
        morph::exec::detail::ModelId const key{9};
        auto executor = std::make_shared<morph::exec::detail::TaskResumer>(strands, key, morph::session::Context{});
        morph::model::detail::ActionDispatcher dispatcher;
        dispatcher.registerAction<CoroModel, CoroEarly>("Coro_Model", "Coro_Early");
        auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
        holder->attachActionLog(log, "coro-early-remote");
        std::promise<std::exception_ptr> outcome;
        auto settled = outcome.get_future();
        strands->post(key, [&] {
            dispatcher.dispatchAsync(
                "Coro_Model", "Coro_Early", *holder, "{}", executor, core::async::StopToken{},
                [&](const std::string&, const std::exception_ptr& error) { outcome.set_value(error); });
        });
        REQUIRE(settled.wait_for(morph::testing::scaledBudget(5s)) == std::future_status::ready);
        CHECK(holds<std::invalid_argument>(settled.get()));
        strands->close();
    }

    auto const offered = log->offered();
    REQUIRE(offered.size() == 1);
    CHECK(offered.front().outcome == morph::journal::Outcome::Failed);
    CHECK(offered.front().actionType == "Coro_Early");
}

TEST_CASE("ActionGate queues an action that arrives during its drain behind the ones already waiting",
          "[coroutine][gate]") {
    morph::model::detail::ActionGate gate;
    std::vector<std::string> order;

    gate.enter([&] { order.emplace_back("a"); });  // takes the gate and keeps it
    REQUIRE_FALSE(gate.tryEnter());
    gate.enter([&] {
        order.emplace_back("b");
        gate.leave();
        // b is done, but c still waits: a newcomer queues behind it rather
        // than starting ahead of it.
        REQUIRE_FALSE(gate.tryEnter());
        gate.enter([&] {
            order.emplace_back("d");
            gate.leave();
        });
    });
    gate.enter([&] {
        order.emplace_back("c");
        gate.leave();
    });
    gate.leave();
    REQUIRE(order == std::vector<std::string>{"a", "b", "c", "d"});

    // Drained, the gate starts an action at once again, by either door.
    REQUIRE(gate.tryEnter());
    gate.leave();
    bool ran = false;
    gate.enter([&] {
        ran = true;
        gate.leave();
    });
    REQUIRE(ran);
}

TEST_CASE("dispatchesAsync tells a Task handler from an ordinary one, and dispatchAsync runs either",
          "[coroutine][remote]") {
    morph::model::detail::ActionDispatcher dispatcher;
    dispatcher.registerAction<CoroModel, CoroDouble>("Coro_Model", "Coro_Double");
    dispatcher.registerAction<CoroModel, CoroLog>("Coro_Model", "Coro_Log");
    REQUIRE(dispatcher.dispatchesAsync("Coro_Model", "Coro_Double"));
    REQUIRE_FALSE(dispatcher.dispatchesAsync("Coro_Model", "Coro_Log"));
    REQUIRE_FALSE(dispatcher.dispatchesAsync("Coro_Model", "Coro_Unknown"));

    // An ordinary handler through dispatchAsync reports at once, and needs no
    // strand executor.
    auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
    std::optional<std::string> result;
    dispatcher.dispatchAsync("Coro_Model", "Coro_Log", *holder, "{}", nullptr, core::async::StopToken{},
                             [&](const std::string& json, const std::exception_ptr& error) {
                                 result = error ? std::string{"error"} : json;
                             });
    REQUIRE(result == "0");
}

TEST_CASE("a Task handler's action that fails its validator is rejected before the handler starts",
          "[coroutine][model]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};

    std::exception_ptr failure;
    handler.execute(CoroValidated{.x = 0}).then([](int) {}).onError([&](const std::exception_ptr& error) {
        failure = error;
    });
    REQUIRE(pumpUntil(exec, [&] { return failure != nullptr; }));
    REQUIRE(holds<morph::model::ValidationError>(failure));

    std::optional<int> ready;
    handler.execute(CoroValidated{.x = 5})
        .then([&](int value) { ready = value; })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(pumpUntil(exec, [&] { return ready.has_value(); }));
    REQUIRE(*ready == 5);
}

TEST_CASE("a Task handler that throws is journalled as Outcome::Failed, locally and through dispatchAsync",
          "[coroutine][model][action_log]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    auto log = std::make_shared<coro_test::SuccessRefusingLog>();
    {
        morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
        auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
        binding->typeId = "Coro_Model";
        binding->modelFactory = [log] {
            auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
            holder->attachActionLog(log, "coro-throws-local");
            return holder;
        };
        morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec, binding};
        std::exception_ptr failure;
        handler.execute(CoroThrow{}).then([](int) {}).onError([&](const std::exception_ptr& error) {
            failure = error;
        });
        REQUIRE(pumpUntil(exec, [&] { return failure != nullptr; }));
    }

    auto const strands = std::make_shared<morph::exec::detail::ModelStrands>(pool);
    morph::exec::detail::ModelId const key{11};
    auto executor = std::make_shared<morph::exec::detail::TaskResumer>(strands, key, morph::session::Context{});
    morph::model::detail::ActionDispatcher dispatcher;
    dispatcher.registerAction<CoroModel, CoroThrow>("Coro_Model", "Coro_Throw");
    auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
    holder->attachActionLog(log, "coro-throws-remote");
    std::promise<std::exception_ptr> outcome;
    auto settled = outcome.get_future();
    strands->post(key, [&] {
        dispatcher.dispatchAsync(
            "Coro_Model", "Coro_Throw", *holder, "{}", executor, core::async::StopToken{},
            [&](const std::string&, const std::exception_ptr& error) { outcome.set_value(error); });
    });
    REQUIRE(settled.wait_for(morph::testing::scaledBudget(5s)) == std::future_status::ready);
    REQUIRE(settled.get() != nullptr);
    strands->close();

    auto const offered = log->offered();
    REQUIRE(offered.size() == 2);
    for (auto const& entry : offered) {
        REQUIRE(entry.outcome == morph::journal::Outcome::Failed);
        REQUIRE(entry.error == "handler failed after a suspension");
    }
}

TEST_CASE("a Task action queued behind a suspended one does not start once a backend switch failed it",
          "[coroutine][model][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    coro_test::SwitchedFlag holdSwitched;
    coro_test::SwitchedFlag queuedSwitched;
    handler.execute(CoroHold{.tag = 1}).then([](int) {}).onError(holdSwitched.handler());
    handler.execute(CoroDouble{.x = 2}).then([](int) {}).onError(queuedSwitched.handler());
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));

    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(exec, [&] { return holdSwitched.seen.load() && queuedSwitched.seen.load(); }));
    probe().release->resolve(100);
    REQUIRE(pumpUntil(exec, [&] { return probe().holdFinished.load(); }));
    exec.runFor(20ms);
    // CoroDouble notes its strand first thing: it never started.
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().onOwnStrand.empty());
}

TEST_CASE("LocalBackend still stops a running Task handler after sweeping many finished ones",
          "[coroutine][model][lifetime]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};

    // More finished Task runs than the backend keeps before sweeping them.
    constexpr int quick = 40;
    std::atomic<int> finished{0};
    for (int index = 0; index < quick; ++index) {
        handler.execute(CoroQuick{.x = index})
            .then([&](int) { finished.fetch_add(1); })
            .onError([](const std::exception_ptr&) {});
    }
    REQUIRE(pumpUntil(exec, [&] { return finished.load() == quick; }));

    // The sweep kept what is still running: a switch stops this one.
    armHold(&exec);
    coro_test::SwitchedFlag holdSwitched;
    handler.execute(CoroHold{.tag = 1}).then([](int) {}).onError(holdSwitched.handler());
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));
    coro_test::switchWithin(bridge, pool);
    REQUIRE(pumpUntil(exec, [&] { return probe().holdCancelled.load() && holdSwitched.seen.load(); }));
}

TEST_CASE("RemoteServer queues an ordinary action behind a suspended Task handler", "[coroutine][model][remote]") {
    coro_test::SchedulerScope const timers;
    morph::exec::MainThreadExecutor exec;
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<CoroModel>("Coro_Model");
    dispatcher.registerAction<CoroModel, CoroHold>("Coro_Model", "Coro_Hold");
    dispatcher.registerAction<CoroModel, CoroLog>("Coro_Model", "Coro_Log");
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, dispatcher, registry);
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};
    morph::bridge::BridgeHandler<CoroModel> handler{bridge, &exec};
    armHold(&exec);

    std::optional<int> held;
    std::optional<int> logged;
    handler.execute(CoroHold{.tag = 1}).then([&](int value) { held = value; }).onError([](const std::exception_ptr&) {
    });
    handler.execute(CoroLog{.tag = 2}).then([&](int value) { logged = value; }).onError([](const std::exception_ptr&) {
    });
    REQUIRE(pumpUntil(exec, [&] {
        std::scoped_lock const lock{probe().mtx};
        return !probe().order.empty();
    }));
    exec.runFor(20ms);
    {
        std::scoped_lock const lock{probe().mtx};
        REQUIRE(probe().order == std::vector<std::string>{"hold-start"});
    }

    probe().release->resolve(100);
    REQUIRE(pumpUntil(exec, [&] { return held.has_value() && logged.has_value(); }));
    // The wire payloads decode to {}, so both tags are 0.
    std::scoped_lock const lock{probe().mtx};
    REQUIRE(probe().order == std::vector<std::string>{"hold-start", "hold-end", "log-0"});
}

TEST_CASE("LocalBackend rejects a call that carries neither localOp nor localOpAsync", "[coroutine][model]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor exec;
    morph::backend::LocalBackend backend{pool};
    auto const mid = backend.registerModel("Coro_Model", morph::model::detail::ModelFactory::create<CoroModel>);

    morph::backend::detail::ActionCall call;
    call.modelTypeId = "Coro_Model";
    call.actionTypeId = "Coro_Log";
    std::string message;
    backend.execute(mid, std::move(call), &exec)
        .then([](const std::shared_ptr<void>&) {})
        .onError([&](const std::exception_ptr& error) {
            try {
                std::rethrow_exception(error);
            } catch (const std::exception& exc) {
                message = exc.what();
            }
        });
    REQUIRE(pumpUntil(exec, [&] { return !message.empty(); }));
    REQUIRE(message.contains("localOp is null"));
}

TEST_CASE("dispatchAsync reports an unknown action through done, not by throwing", "[coroutine][remote]") {
    morph::model::detail::ActionDispatcher dispatcher;
    auto holder = morph::model::detail::ModelFactory::create<CoroModel>();
    std::string message;
    dispatcher.dispatchAsync("Coro_Model", "Coro_Unknown", *holder, "{}", nullptr, core::async::StopToken{},
                             [&](const std::string&, const std::exception_ptr& error) {
                                 try {
                                     std::rethrow_exception(error);
                                 } catch (const std::exception& exc) {
                                     message = exc.what();
                                 }
                             });
    REQUIRE(message == "unknown action: Coro_Model/Coro_Unknown");
}

TEST_CASE("ActionGate counts a second thread inside it as an overlap", "[coroutine][gate]") {
    morph::model::detail::ActionGate gate;
    std::promise<void> inside;
    std::promise<void> release;
    auto released = release.get_future();
    std::thread holder{[&] {
        gate.enter([&] {
            inside.set_value();
            // Bounded: the test body releases it right after looking.
            static_cast<void>(released.wait_for(5s));
        });
    }};
    REQUIRE(inside.get_future().wait_for(morph::testing::scaledBudget(5s)) == std::future_status::ready);

    // The holder is still inside enter(); this thread touching the gate now is
    // exactly the misuse the counter exists to catch.
    auto const before = morph::model::detail::ActionGate::overlapsObserved();
    REQUIRE_FALSE(gate.tryEnter());
    REQUIRE(morph::model::detail::ActionGate::overlapsObserved() > before);

    release.set_value();
    holder.join();
}

// ── Handlers that throw something that is not a std::exception ───────────────

namespace coro_test {
struct ForeignPlain {
    int tag = 0;
};
struct ForeignPreTask {
    int tag = 0;
};
/// A model whose handlers fail with an `int`, an ordinary one and a Task handler that throws
/// before it returns its Task.
struct ForeignThrowModel {
    // NOLINTBEGIN(readability-convert-member-functions-to-static, hicpp-exception-baseclass, bugprone-std-exception-baseclass)
    int execute(const ForeignPlain& /*action*/) { throw 42; }
    core::async::Task<int> execute(const ForeignPreTask& /*action*/) { throw 43; }
    // NOLINTEND(readability-convert-member-functions-to-static, hicpp-exception-baseclass, bugprone-std-exception-baseclass)
};
}  // namespace coro_test

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define CORO_FOREIGN_ACTION(ACTION, NAME)                                                         \
    template <>                                                                                   \
    struct morph::model::ActionTraits<coro_test::ACTION> {                                        \
        using Result = int;                                                                       \
        static constexpr std::string_view typeId() { return NAME; }                               \
        static std::string toJson(const coro_test::ACTION&) { return "{}"; }                      \
        static coro_test::ACTION fromJson(std::string_view) { return {}; }                        \
        static std::string resultToJson(const int& result) { return std::to_string(result); }     \
        static int resultFromJson(std::string_view json) { return std::stoi(std::string{json}); } \
    };
// NOLINTNEXTLINE(modernize-use-string-view)
CORO_FOREIGN_ACTION(ForeignPlain, "Coro_ForeignPlain")
// NOLINTNEXTLINE(modernize-use-string-view)
CORO_FOREIGN_ACTION(ForeignPreTask, "Coro_ForeignPreTask")
#undef CORO_FOREIGN_ACTION

template <>
struct morph::model::ModelTraits<coro_test::ForeignThrowModel> {
    static constexpr std::string_view typeId() { return "Coro_ForeignThrowModel"; }
};

TEST_CASE("dispatchAsync hands a handler's non-std exception to done", "[coroutine][remote]") {
    morph::model::detail::ActionDispatcher dispatcher;
    dispatcher.registerAction<coro_test::ForeignThrowModel, coro_test::ForeignPlain>("Coro_ForeignThrowModel",
                                                                                     "Coro_ForeignPlain");
    dispatcher.registerAction<coro_test::ForeignThrowModel, coro_test::ForeignPreTask>("Coro_ForeignThrowModel",
                                                                                       "Coro_ForeignPreTask");
    auto holder = morph::model::detail::ModelFactory::create<coro_test::ForeignThrowModel>();

    auto const thrownBy = [&](std::string_view action) {
        int thrown = 0;
        bool called = false;
        dispatcher.dispatchAsync("Coro_ForeignThrowModel", action, *holder, "{}", nullptr, core::async::StopToken{},
                                 [&](const std::string&, const std::exception_ptr& error) {
                                     called = true;
                                     REQUIRE(error != nullptr);
                                     try {
                                         std::rethrow_exception(error);
                                     } catch (int const& value) {
                                         thrown = value;
                                     }
                                 });
        REQUIRE(called);
        return thrown;
    };
    CHECK(thrownBy("Coro_ForeignPlain") == 42);
    CHECK(thrownBy("Coro_ForeignPreTask") == 43);
}

// ── A result whose move fails after the handler committed ────────────────────
namespace coro_test {

/// While set, every move of a `FragileResult` throws. A handler sets it once its
/// mutation is done, so the first move the framework makes of the result fails.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a handler sets it, the result's moves read it.
inline std::atomic<bool> fragileMovesThrow{false};

/// How many times a `FragileResult` has been move-constructed, a throwing move included.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): each move counts here; the test reads it.
inline std::atomic<int> fragileMoves{0};

/// A result type whose move constructor throws on demand.
struct FragileResult {
    int value = 0;

    FragileResult() = default;
    // Implicit, so a Task handler's `co_return` builds the result in its promise
    // rather than moving a temporary there.
    // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions)
    FragileResult(int committed) : value{committed} {}
    FragileResult(const FragileResult&) = default;
    // NOLINTNEXTLINE(performance-noexcept-move-constructor,bugprone-exception-escape,cppcoreguidelines-noexcept-move-operations)
    FragileResult(FragileResult&& other) : value{other.value} {
        fragileMoves.fetch_add(1);
        if (fragileMovesThrow.load()) {
            throw std::runtime_error{"result move failed"};
        }
    }
    FragileResult& operator=(const FragileResult&) = default;
    FragileResult& operator=(FragileResult&&) = default;
    ~FragileResult() = default;
};

/// `breakMove`: whether the handler's result fails to move once committed.
struct FragileSync {
    int amount = 0;
    bool breakMove = true;
};
struct FragileTask {
    int amount = 0;
    bool breakMove = true;
};
struct FragileRead {
    int unused = 0;
};

/// One model with an ordinary handler and a Task handler, each of which commits
/// its mutation before the framework moves its result.
struct FragileModel {
    int committed = 0;

    FragileResult execute(const FragileSync& action) {
        committed += action.amount;
        fragileMovesThrow = action.breakMove;
        return FragileResult{committed};
    }
    core::async::Task<FragileResult> execute(FragileTask action) {
        committed += action.amount;
        fragileMovesThrow = action.breakMove;
        co_return committed;
    }
    [[nodiscard]] int execute(const FragileRead& /*action*/) const { return committed; }
};

/// A sink that keeps every entry it is offered, on the thread that offers it.
class KeepingLog : public morph::journal::IActionLog {
public:
    void append(morph::journal::LogEntry entry) override {
        std::scoped_lock const lock{_mtx};
        _kept.push_back(std::move(entry));
    }
    void flush() override {}
    [[nodiscard]] std::vector<morph::journal::LogEntry> entries(std::string_view /*entityKey*/ = {}) const override {
        std::scoped_lock const lock{_mtx};
        return _kept;
    }

private:
    mutable std::mutex _mtx;
    std::vector<morph::journal::LogEntry> _kept;
};

/// What one execution of a fragile action left behind.
struct FragileRun {
    std::exception_ptr failure;
    bool delivered = false;
    int committed = -1;
    std::vector<morph::journal::LogEntry> entries;
};

}  // namespace coro_test

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage): an explicit specialisation cannot come from a template.
#define CORO_FRAGILE_ACTION(ACTION, NAME)                                                                    \
    template <>                                                                                              \
    struct morph::model::ActionTraits<ACTION> {                                                              \
        using Result = coro_test::FragileResult;                                                             \
        static constexpr std::string_view typeId() { return NAME; }                                          \
        static std::string toJson(const ACTION& action) {                                                    \
            return R"({"amount":)" + std::to_string(action.amount) + "}";                                    \
        }                                                                                                    \
        static ACTION fromJson(std::string_view) { return {}; }                                              \
        static std::string resultToJson(const Result& result) { return std::to_string(result.value); }       \
        static Result resultFromJson(std::string_view json) { return Result{std::stoi(std::string{json})}; } \
    };
CORO_FRAGILE_ACTION(coro_test::FragileSync, "Coro_FragileSync")
CORO_FRAGILE_ACTION(coro_test::FragileTask, "Coro_FragileTask")
#undef CORO_FRAGILE_ACTION

template <>
struct morph::model::ActionTraits<coro_test::FragileRead> {
    using Result = int;
    static constexpr ::morph::model::Loggable loggable = ::morph::model::Loggable::No;
    static constexpr std::string_view typeId() { return "Coro_FragileRead"; }
    static std::string toJson(const coro_test::FragileRead&) { return "{}"; }
    static coro_test::FragileRead fromJson(std::string_view) { return {}; }
    static std::string resultToJson(const int& result) { return std::to_string(result); }
    static int resultFromJson(std::string_view json) { return std::stoi(std::string{json}); }
};
template <>
struct morph::model::ModelTraits<coro_test::FragileModel> {
    static constexpr std::string_view typeId() { return "Coro_FragileModel"; }
};

// The helpers execute the fragile actions, so they follow the actions' traits.
namespace coro_test {
namespace {

/// Executes @p action through `Bridge`'s in-process path with a journal attached,
/// then reads the model back.
/// @param action The action.
/// @return What the execution left behind.
template <typename Action>
FragileRun runFragile(Action action) {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), exec};
    auto log = std::make_shared<KeepingLog>();
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "Coro_FragileModel";
    binding->modelFactory = [log] {
        auto holder = morph::model::detail::ModelFactory::create<FragileModel>();
        holder->attachActionLog(log, "fragile");
        return holder;
    };
    morph::bridge::BridgeHandler<FragileModel> handler{bridge, &exec, binding};

    FragileRun run;
    std::atomic<bool> settled{false};
    handler.execute(std::move(action))
        .then([&](const FragileResult&) {
            run.delivered = true;
            settled = true;
        })
        .onError([&](const std::exception_ptr& error) {
            run.failure = error;
            settled = true;
        });
    REQUIRE(pumpUntil(exec, [&] { return settled.load(); }));
    fragileMovesThrow = false;

    handler.execute(FragileRead{})
        .then([&](int value) { run.committed = value; })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(pumpUntil(exec, [&] { return run.committed != -1; }));
    run.entries = log->entries();
    return run;
}

/// @return Whether @p entries holds an `Outcome::Failed` entry.
[[nodiscard]] bool anyFailed(const std::vector<morph::journal::LogEntry>& entries) {
    return std::ranges::any_of(entries, [](const morph::journal::LogEntry& entry) {
        return entry.outcome == morph::journal::Outcome::Failed;
    });
}

/// @return The `what()` of the `std::exception` @p error holds, or empty for anything else.
[[nodiscard]] std::string failureText(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& exc) {
        return exc.what();
    } catch (...) {
        return {};
    }
}

/// Requires that @p run's caller was told its committed action was not recorded, and that the journal holds
/// neither a rejection nor a success without its result.
void requireRecordingFailure(const FragileRun& run) {
    REQUIRE_FALSE(run.delivered);
    REQUIRE(run.failure != nullptr);
    CHECK_FALSE(anyFailed(run.entries));
    CHECK(run.entries.empty());
    CHECK(failureText(run.failure) == "action executed but was not recorded: result move failed");
    auto const seen = recordingError(run.failure);
    REQUIRE(seen.has_value());
    REQUIRE(seen->cause() == "result move failed");
    REQUIRE(seen->result().empty());
}

}  // namespace
}  // namespace coro_test

TEST_CASE("an ordinary handler's and a Task handler's movable result are recorded as a success",
          "[coroutine][model][action_log]") {
    auto const sync = coro_test::runFragile(coro_test::FragileSync{.amount = 7, .breakMove = false});
    auto const task = coro_test::runFragile(coro_test::FragileTask{.amount = 5, .breakMove = false});

    for (auto const* run : {&sync, &task}) {
        REQUIRE(run->delivered);
        REQUIRE(run->failure == nullptr);
        REQUIRE(run->entries.size() == 1);
        REQUIRE(run->entries.front().outcome == morph::journal::Outcome::Succeeded);
    }
    REQUIRE(sync.committed == 7);
    REQUIRE(sync.entries.front().result == "7");
    REQUIRE(task.committed == 5);
    REQUIRE(task.entries.front().result == "5");
}

TEST_CASE("an ordinary handler's result that fails to move after the commit is a recording failure, not a rejection",
          "[coroutine][model][action_log]") {
    auto const run = coro_test::runFragile(coro_test::FragileSync{.amount = 7});

    // The handler ran to its end: the model keeps the mutation.
    REQUIRE(run.committed == 7);
    coro_test::requireRecordingFailure(run);
}

TEST_CASE("a Task handler's result that fails to move after the commit is a recording failure, not a rejection",
          "[coroutine][model][action_log]") {
    auto const run = coro_test::runFragile(coro_test::FragileTask{.amount = 5});

    // The Task completed: the model keeps the mutation, and the one move the
    // in-process path makes -- into the Completion's box -- is what failed.
    REQUIRE(run.committed == 5);
    coro_test::requireRecordingFailure(run);
}

TEST_CASE("the server's Task runner records a result that cannot move, because it never moves it",
          "[coroutine][model][action_log][remote]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const strands = std::make_shared<morph::exec::detail::ModelStrands>(pool);
    morph::exec::detail::ModelId const key{11};
    auto executor = std::make_shared<morph::exec::detail::TaskResumer>(strands, key, morph::session::Context{});
    morph::model::detail::ActionDispatcher dispatcher;
    dispatcher.registerAction<coro_test::FragileModel, coro_test::FragileTask>("Coro_FragileModel",
                                                                               "Coro_FragileTask");
    auto holder = morph::model::detail::ModelFactory::create<coro_test::FragileModel>();
    auto log = std::make_shared<coro_test::KeepingLog>();
    holder->attachActionLog(log, "fragile-remote");

    // The wire payload decodes to a default action: amount 0, and every move of
    // the result throws once the handler has committed.
    std::promise<std::pair<std::string, std::exception_ptr>> outcome;
    auto settled = outcome.get_future();
    coro_test::fragileMoves = 0;
    strands->post(key, [&] {
        dispatcher.dispatchAsync("Coro_FragileModel", "Coro_FragileTask", *holder, "{}", executor,
                                 core::async::StopToken{},
                                 [&](const std::string& resultJson, const std::exception_ptr& error) {
                                     outcome.set_value({resultJson, error});
                                 });
    });
    REQUIRE(settled.wait_for(morph::testing::scaledBudget(5s)) == std::future_status::ready);
    auto const [resultJson, error] = settled.get();
    auto const moves = coro_test::fragileMoves.load();
    coro_test::fragileMovesThrow = false;
    strands->close();

    // The result is serialised where the handler left it: the reply carries it,
    // and the journal records the committed action as a success, never as Failed.
    REQUIRE(error == nullptr);
    REQUIRE(resultJson == "0");
    REQUIRE(moves == 0);
    auto const entries = log->entries();
    REQUIRE_FALSE(coro_test::anyFailed(entries));
    REQUIRE(entries.size() == 1);
    REQUIRE(entries.front().outcome == morph::journal::Outcome::Succeeded);
    REQUIRE(entries.front().result == "0");
}

TEST_CASE("the Task driver hands its handler's result to done in place, and frees the handler after done",
          "[coroutine][model]") {
    coro_test::SchedulerScope const timers;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const strands = std::make_shared<morph::exec::detail::ModelStrands>(pool);
    morph::exec::detail::ModelId const key{12};
    auto executor = std::make_shared<morph::exec::detail::TaskResumer>(strands, key, morph::session::Context{});
    coro_test::FragileModel model;

    struct Seen {
        int value = -1;
        int movesBeforeDone = -1;
        bool error = true;
    };
    std::promise<Seen> outcome;
    auto settled = outcome.get_future();
    coro_test::fragileMoves = 0;
    strands->post(key, [&] {
        morph::model::detail::startTaskHandler<coro_test::FragileResult>(
            executor, model.execute(coro_test::FragileTask{.amount = 9}), core::async::StopToken{},
            [&](coro_test::FragileResult* result, const std::exception_ptr& error) {
                outcome.set_value(Seen{.value = result != nullptr ? result->value : -1,
                                       .movesBeforeDone = coro_test::fragileMoves.load(),
                                       .error = error != nullptr});
            });
    });
    REQUIRE(settled.wait_for(morph::testing::scaledBudget(5s)) == std::future_status::ready);
    auto const seen = settled.get();
    coro_test::fragileMovesThrow = false;
    strands->close();

    // Every move of the result would throw; the driver makes none, before done
    // or after it, so done sees the committed value and nothing terminates.
    REQUIRE_FALSE(seen.error);
    REQUIRE(seen.value == 9);
    REQUIRE(seen.movesBeforeDone == 0);
    REQUIRE(coro_test::fragileMoves.load() == 0);
}
