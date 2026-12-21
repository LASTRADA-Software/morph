// SPDX-License-Identifier: Apache-2.0

// The thread pool's queue, and what the pool builds on it: no task lost,
// doubled or reordered, no worker asleep beside a queued task, and a pool that
// may be destroyed as soon as its last task has run.
//
// The cases with threads run twice where the platform can pin threads: spread
// over the machine, and on one processor. On one processor a thread that is
// preempted between two steps keeps every other thread waiting for it, which is
// the schedule Valgrind imposes on everything it runs.
//
// Every wait here ends in sleeps or blocks. A wait that only polls and yields
// can keep the thread it waits for off a processor they share, wherever the
// scheduler hands the processor straight back to the yielding thread.

#include <algorithm>
#include <atomic>
#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <latch>
#include <memory>
#include <morph/core/detail/task_queue.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <mutex>
#include <new>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "oom_injector.hpp"
#include "test_support.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#elifdef __linux__
#include <sched.h>
#endif

namespace {

using namespace std::chrono_literals;
using morph::exec::PoolOptions;
using morph::exec::ThreadPoolExecutor;
using morph::exec::detail::Backoff;
using morph::exec::detail::TaskQueue;

// Long enough for a loaded machine under a sanitizer, and only ever spent by a failing case.
constexpr auto kPatience = 60s;

// Runs the threads a case starts from here on on one processor, and restores the affinity when it ends. On
// Windows the affinity is the process's. On Linux it is the calling thread's, which every thread it starts
// afterwards inherits: the pool's workers and the case's posters.
class OneCore {
public:
#if defined(_WIN32) || defined(__linux__)
    static constexpr bool kAvailable = true;
#else
    static constexpr bool kAvailable = false;
#endif

    explicit OneCore(bool wanted) {
        if (!wanted) {
            return;
        }
#ifdef _WIN32
        DWORD_PTR system = 0;
        if (GetProcessAffinityMask(GetCurrentProcess(), &_saved, &system) != 0 && _saved != 0) {
            DWORD_PTR const lowest = _saved & (~_saved + 1);
            _pinned = SetProcessAffinityMask(GetCurrentProcess(), lowest) != 0;
        }
#elifdef __linux__
        if (sched_getaffinity(0, sizeof(_saved), &_saved) == 0) {
            // size_t, not int: glibc's CPU_ISSET and CPU_SET take the index as size_t.
            for (std::size_t cpu = 0; cpu < std::size_t{CPU_SETSIZE}; ++cpu) {
                if (CPU_ISSET(cpu, &_saved)) {
                    cpu_set_t one;
                    CPU_ZERO(&one);
                    CPU_SET(cpu, &one);
                    _pinned = sched_setaffinity(0, sizeof(one), &one) == 0;
                    break;
                }
            }
        }
#endif
    }

    ~OneCore() {
        if (!_pinned) {
            return;
        }
#ifdef _WIN32
        SetProcessAffinityMask(GetCurrentProcess(), _saved);
#elifdef __linux__
        sched_setaffinity(0, sizeof(_saved), &_saved);
#endif
    }

    OneCore(OneCore const&) = delete;
    OneCore& operator=(OneCore const&) = delete;
    OneCore(OneCore&&) = delete;
    OneCore& operator=(OneCore&&) = delete;

    [[nodiscard]] bool pinned() const noexcept { return _pinned; }

    // Whether the calling thread may run on one processor only: on Linux, whether a thread started after the pin
    // inherited it.
    [[nodiscard]] static bool callerPinned() noexcept {
#ifdef _WIN32
        DWORD_PTR process = 0;
        DWORD_PTR system = 0;
        return GetProcessAffinityMask(GetCurrentProcess(), &process, &system) != 0 && std::has_single_bit(process);
#elifdef __linux__
        cpu_set_t set;
        return sched_getaffinity(0, sizeof(set), &set) == 0 && CPU_COUNT(&set) == 1;
#else
        return false;
#endif
    }

private:
#ifdef _WIN32
    DWORD_PTR _saved = 0;
#elifdef __linux__
    cpu_set_t _saved{};
#endif
    bool _pinned = false;
};

// Where a case's threads run: spread over the machine, or all on one processor.
enum class Schedule : std::uint8_t { Spread, OneCore };

// Both schedules where threads can be pinned, else only the spread one.
std::vector<Schedule> schedules() {
    if constexpr (OneCore::kAvailable) {
        return {Schedule::Spread, Schedule::OneCore};
    } else {
        return {Schedule::Spread};
    }
}

// How many rounds a threaded case makes: the native count, divided by MORPH_TEST_TIMEOUT_SCALE. Under a tool that
// runs every step that many times slower (memcheck), a round costs that much more and explores the same interleavings.
int rounds(int native) { return std::max(1, native / morph::testing::timeoutScale()); }

bool waitFor(std::function<bool()> const& pred, std::chrono::steady_clock::duration patience = kPatience) {
    auto const begin = std::chrono::steady_clock::now();
    while (!pred()) {
        auto const waited = std::chrono::steady_clock::now() - begin;
        if (waited >= patience) {
            return false;
        }
        // Yields at first: where the sleep clock is coarse, a sleep is a thousand times longer than the waits here.
        if (waited < 2ms) {
            std::this_thread::yield();
        } else {
            std::this_thread::sleep_for(50us);
        }
    }
    return true;
}

void push(TaskQueue& queue, std::function<void()> task) { TaskQueue::publish(queue.claim(), task); }

PoolOptions spinning(std::chrono::microseconds spin) {
    PoolOptions options;
    options.spinBeforeSleep = spin;
    return options;
}

// The smallest allocation that can only be one of the queue's blocks.
constexpr std::size_t kBlockBytes = TaskQueue::kBlockTasks * sizeof(std::function<void()>);

}  // namespace

TEST_CASE("TaskQueue: tasks come out in the order they were claimed, across blocks", "[executor][task-queue]") {
    TaskQueue queue;
    std::vector<int> ran;
    constexpr int kTasks = (static_cast<int>(TaskQueue::kBlockTasks) * 3) + 5;
    for (int i = 0; i < kTasks; ++i) {
        CHECK(queue.size() == static_cast<std::size_t>(i));
        push(queue, [&ran, i] { ran.push_back(i); });
    }
    for (int i = 0; i < kTasks; ++i) {
        std::function<void()> task;
        REQUIRE(queue.tryPop(task));
        CHECK(queue.size() == static_cast<std::size_t>(kTasks - i - 1));
        task();
    }
    std::function<void()> none;
    CHECK_FALSE(queue.tryPop(none));
    CHECK(queue.empty());
    REQUIRE(ran.size() == static_cast<std::size_t>(kTasks));
    CHECK(std::ranges::is_sorted(ran));
}

TEST_CASE("TaskQueue: an alternating push and pop crosses every block boundary", "[executor][task-queue]") {
    TaskQueue queue;
    int ran = 0;
    for (int i = 0; i < static_cast<int>(TaskQueue::kBlockTasks) * 5; ++i) {
        push(queue, [&ran] { ++ran; });
        CHECK_FALSE(queue.empty());
        std::function<void()> task;
        REQUIRE(queue.tryPop(task));
        task();
        CHECK(queue.empty());
        std::function<void()> none;
        CHECK_FALSE(queue.tryPop(none));
    }
    CHECK(ran == static_cast<int>(TaskQueue::kBlockTasks) * 5);
}

TEST_CASE("TaskQueue: a claimed task counts as queued, and its popper waits for the publish",
          "[executor][task-queue]") {
    TaskQueue queue;
    auto const place = queue.claim();
    CHECK(queue.size() == 1);
    std::atomic<bool> popped{false};
    std::atomic<bool> published{false};
    std::atomic<bool> early{false};
    std::thread popper{[&] {
        std::function<void()> task;
        bool const took = queue.tryPop(task);
        early.store(!published.load());
        if (took && task) {
            task();
        }
    }};
    // The popper has taken the place once the queue no longer counts it.
    bool const taken = waitFor([&] { return queue.empty(); });
    std::function<void()> task = [&] { popped.store(true); };
    published.store(true);
    TaskQueue::publish(place, task);
    popper.join();
    CHECK(taken);
    CHECK(popped.load());
    CHECK_FALSE(early.load());
}

TEST_CASE("TaskQueue: destruction releases the queued tasks without running them", "[executor][task-queue]") {
    auto const held = std::make_shared<int>(0);
    {
        TaskQueue queue;
        for (std::size_t i = 0; i < TaskQueue::kBlockTasks * 2; ++i) {
            push(queue, [held] { ++*held; });
        }
        CHECK(held.use_count() == static_cast<long>((TaskQueue::kBlockTasks * 2) + 1));
    }
    CHECK(*held == 0);
    CHECK(held.use_count() == 1);
}

TEST_CASE("TaskQueue: many pushers and poppers move every task once, each pusher's in order",
          "[executor][task-queue][stress]") {
    auto const schedule = GENERATE(from_range(schedules()));
    OneCore const core{schedule == Schedule::OneCore};
    REQUIRE(core.pinned() == (schedule == Schedule::OneCore));
    constexpr int kPushers = 4;
    constexpr int kPoppers = 4;
    int const each = rounds(20000);
    TaskQueue queue;
    std::vector<std::atomic<int>> runs(static_cast<std::size_t>(kPushers * each));
    std::atomic<int> total{0};
    std::atomic<int> disorder{0};
    std::latch start{kPushers + kPoppers};
    std::vector<std::thread> threads;
    threads.reserve(kPushers + kPoppers);
    for (int p = 0; p < kPushers; ++p) {
        threads.emplace_back([&, p] {
            start.arrive_and_wait();
            for (int i = 0; i < each; ++i) {
                push(queue, [&, p, i] { runs[static_cast<std::size_t>((p * each) + i)].fetch_add(1); });
            }
        });
    }
    for (int c = 0; c < kPoppers; ++c) {
        threads.emplace_back([&] {
            start.arrive_and_wait();
            Backoff backoff;
            while (total.load() < kPushers * each) {
                std::function<void()> task;
                if (queue.tryPop(task)) {
                    task();
                    total.fetch_add(1);
                    backoff = {};
                } else {
                    backoff.snooze();
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(std::ranges::all_of(runs, [](auto const& count) { return count.load() == 1; }));
    CHECK(queue.empty());

    // Order is observed by one popper: what each pusher claimed comes out in the order it claimed it.
    std::latch again{kPushers};
    std::vector<std::thread> pushers;
    pushers.reserve(kPushers);
    std::vector<int> last(kPushers, -1);
    for (int p = 0; p < kPushers; ++p) {
        pushers.emplace_back([&, p] {
            again.arrive_and_wait();
            for (int i = 0; i < each; ++i) {
                push(queue, [&, p, i] {
                    auto& seen = last[static_cast<std::size_t>(p)];
                    disorder.fetch_add(i == seen + 1 ? 0 : 1);
                    seen = i;
                });
            }
        });
    }
    Backoff backoff;
    for (int taken = 0; taken < kPushers * each;) {
        std::function<void()> task;
        if (queue.tryPop(task)) {
            task();
            ++taken;
            backoff = {};
        } else {
            backoff.snooze();
        }
    }
    for (auto& thread : pushers) {
        thread.join();
    }
    CHECK(disorder.load() == 0);
}

TEST_CASE("TaskQueue: a claim that cannot allocate leaves the queue as it was (OomInjector)",
          "[executor][task-queue][oom-injector]") {
    TaskQueue queue;
    std::vector<std::size_t> ran;
    std::size_t queued = 0;
    for (; queued + 1 < TaskQueue::kBlockTasks; ++queued) {
        push(queue, [&ran, queued] { ran.push_back(queued); });
    }
    // The next claim takes the block's last slot, so it needs the next block.
    {
        morph::testkit::OomInjector const inject{kBlockBytes};
        CHECK_THROWS_AS((void)queue.claim(), std::bad_alloc);
    }
    CHECK(queue.size() == queued);
    for (; queued < TaskQueue::kBlockTasks + 3; ++queued) {
        push(queue, [&ran, queued] { ran.push_back(queued); });
    }
    std::function<void()> task;
    while (queue.tryPop(task)) {
        task();
        task = nullptr;
    }
    CHECK(ran.size() == queued);
    CHECK(std::ranges::is_sorted(ran));
}

TEST_CASE(
    "ThreadPoolExecutor: a post that cannot allocate throws, drops its task, and leaves the pool working "
    "(OomInjector)",
    "[executor][task-queue][oom-injector]") {
    auto const held = std::make_shared<std::atomic<int>>(0);
    int accepted = 0;
    int refused = 0;
    {
        ThreadPoolExecutor pool{2};
        for (std::size_t i = 0; i < TaskQueue::kBlockTasks * 3; ++i) {
            std::function<void()> task = [held] { held->fetch_add(1); };
            try {
                // Armed for this one post: it fires only in a post that needs a block.
                morph::testkit::OomInjector const inject{kBlockBytes};
                pool.post(std::move(task));
                ++accepted;
            } catch (std::bad_alloc const&) {
                ++refused;
            }
            if (refused == 1) {
                break;
            }
        }
        REQUIRE(refused == 1);
        for (std::size_t i = 0; i < TaskQueue::kBlockTasks * 2; ++i) {
            pool.post([held] { held->fetch_add(1); });
            ++accepted;
        }
    }
    CHECK(held->load() == accepted);
    CHECK(held.use_count() == 1);
}

TEST_CASE("ThreadPoolExecutor: one worker runs each poster's tasks in the order they were posted",
          "[executor][task-queue]") {
    // On one processor a poster is preempted between claiming its place and filling it, and the worker waits for it.
    auto const schedule = GENERATE(from_range(schedules()));
    OneCore const core{schedule == Schedule::OneCore};
    REQUIRE(core.pinned() == (schedule == Schedule::OneCore));
    constexpr int kPosters = 4;
    int const each = rounds(5000);
    std::vector<int> last(kPosters, -1);  // touched by the one worker only
    int disorder = 0;
    {
        ThreadPoolExecutor pool{1};
        std::vector<std::thread> posters;
        posters.reserve(kPosters);
        for (int p = 0; p < kPosters; ++p) {
            posters.emplace_back([&, p] {
                for (int i = 0; i < each; ++i) {
                    pool.post([&, p, i] {
                        auto& seen = last[static_cast<std::size_t>(p)];
                        disorder += i == seen + 1 ? 0 : 1;
                        seen = i;
                    });
                }
            });
        }
        for (auto& poster : posters) {
            poster.join();
        }
    }
    CHECK(disorder == 0);
    CHECK(std::ranges::all_of(last, [each](int seen) { return seen == each - 1; }));
}

// Mutation: drop the look at the queue after a worker registers as idle, and a task stays queued beside a sleeping
// worker.
TEST_CASE("ThreadPoolExecutor: no worker sleeps beside a queued task, whatever the post races",
          "[executor][task-queue][stress]") {
    auto const spin = GENERATE(0us, 5us, 25us);
    // One of each is the sharpest case: nobody else's post or wake can hide a lost one.
    auto const threads = GENERATE(1, 3);
    auto const schedule = GENERATE(from_range(schedules()));
    OneCore const core{schedule == Schedule::OneCore};
    REQUIRE(core.pinned() == (schedule == Schedule::OneCore));
    int const roundCount = rounds(20000);
    std::atomic<int> stuck{0};
    {
        ThreadPoolExecutor pool{static_cast<std::size_t>(threads), spinning(spin)};
        std::vector<std::thread> posters;
        posters.reserve(static_cast<std::size_t>(threads));
        for (int p = 0; p < threads; ++p) {
            posters.emplace_back([&] {
                std::atomic<int> delay{0};
                for (int round = 0; round < roundCount && stuck.load() == 0; ++round) {
                    // The poster waits its task out and posts the next one a varying few nanoseconds later, so the
                    // posts sweep over the worker's way from that task to its sleep.
                    for (int i = 0; i < round % 251; ++i) {
                        delay.fetch_add(1, std::memory_order_relaxed);
                    }
                    // Shared with the task, so that a poster that gives up on it may leave: the pool's destruction
                    // runs it later.
                    auto const ran = std::make_shared<std::atomic<bool>>(false);
                    pool.post([ran] { ran->store(true); });
                    if (!waitFor([&ran] { return ran->load(); })) {
                        stuck.fetch_add(1);
                    }
                }
            });
        }
        for (auto& poster : posters) {
            poster.join();
        }
    }
    CHECK(stuck.load() == 0);
}

TEST_CASE("ThreadPoolExecutor: blocking tasks posted together each get a worker", "[executor][task-queue]") {
    auto const spin = GENERATE(0us, 25us);
    auto const posters = GENERATE(1, 4);
    auto const schedule = GENERATE(from_range(schedules()));
    OneCore const core{schedule == Schedule::OneCore};
    REQUIRE(core.pinned() == (schedule == Schedule::OneCore));
    constexpr int kWorkers = 4;
    ThreadPoolExecutor pool{kWorkers, spinning(spin)};
    int const roundCount = rounds(200);
    for (int round = 0; round < roundCount; ++round) {
        if (round % 2 == 0) {
            // Every other round starts with the whole pool asleep.
            REQUIRE(waitFor([&] { return pool.sleepingWorkers() == kWorkers; }));
        }
        std::atomic<int> arrived{0};
        std::atomic<int> met{0};
        std::atomic<int> left{0};
        std::atomic<int> unpinned{0};
        auto const task = [&] {
            unpinned.fetch_add(core.pinned() && !OneCore::callerPinned() ? 1 : 0);
            // Each waits for all the others, so they finish only side by side.
            arrived.fetch_add(1);
            met.fetch_add(waitFor([&] { return arrived.load() == kWorkers; }) ? 1 : 0);
            left.fetch_add(1);
        };
        std::vector<std::thread> threads;
        threads.reserve(static_cast<std::size_t>(posters));
        for (int p = 0; p < posters; ++p) {
            threads.emplace_back([&] {
                for (int i = 0; i < kWorkers / posters; ++i) {
                    pool.post(task);
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
        bool const done = waitFor([&] { return left.load() == kWorkers; });
        REQUIRE(done);
        REQUIRE(met.load() == kWorkers);
        REQUIRE(unpinned.load() == 0);
    }
}

TEST_CASE("ThreadPoolExecutor: destruction runs what is queued and what those tasks post", "[executor][task-queue]") {
    constexpr int kRoots = 200;
    constexpr int kDepth = 5;
    std::atomic<int> ran{0};
    std::function<void(int)> grow;
    {
        ThreadPoolExecutor pool{3};
        grow = [&](int depth) {
            ran.fetch_add(1);
            if (depth > 1) {
                pool.post([&grow, depth] { grow(depth - 1); });
            }
        };
        for (int i = 0; i < kRoots; ++i) {
            pool.post([&grow] { grow(kDepth); });
        }
    }
    CHECK(ran.load() == kRoots * kDepth);
}

// The poster is another thread than the one that destroys the pool, and nothing but the task orders the two. Under a
// sanitizer, a post that touches the pool after its task could run is reported here.
TEST_CASE("ThreadPoolExecutor: a task may end the pool while its poster is still inside post",
          "[executor][task-queue]") {
    auto const spin = GENERATE(0us, 25us);
    auto const schedule = GENERATE(from_range(schedules()));
    OneCore const core{schedule == Schedule::OneCore};
    REQUIRE(core.pinned() == (schedule == Schedule::OneCore));
    int ran = 0;
    int unseen = 0;
    int const pools = rounds(300);
    for (int i = 0; i < pools; ++i) {
        auto pool = std::make_unique<ThreadPoolExecutor>(2, spinning(spin));
        std::binary_semaphore done{0};
        std::thread poster{[raw = pool.get(), &done, &ran] {
            raw->post([&done, &ran] {
                ++ran;
                done.release();
            });
        }};
        // A task that never runs fails the case here instead of stopping the run: the destruction below runs it.
        if (!done.try_acquire_for(kPatience)) {
            ++unseen;
        }
        pool.reset();
        poster.join();
    }
    CHECK(unseen == 0);
    CHECK(ran == pools);
}

TEST_CASE("ThreadPoolExecutor: a throwing task is logged and its worker goes on", "[executor][task-queue]") {
    std::mutex mtx;
    std::vector<std::string> logged;
    morph::log::ScopedLoggerOverride const guard{[&](morph::log::LogLevel, std::string_view message) {
        std::scoped_lock const lock{mtx};
        logged.emplace_back(message);
    }};
    std::atomic<int> ran{0};
    {
        ThreadPoolExecutor pool{1};
        pool.post([] { throw std::runtime_error{"boom"}; });
        pool.post([&ran] { ran.fetch_add(1); });
        pool.post([] { throw 42; });  // NOLINT(hicpp-exception-baseclass): the catch-all is what is tested
        pool.post([&ran] { ran.fetch_add(1); });
    }
    CHECK(ran.load() == 2);
    CHECK(std::ranges::count(logged, "[thread-pool] task threw: boom") == 1);
    CHECK(std::ranges::count(logged, "[thread-pool] task threw unknown exception") == 1);
}

// Mutation: let a pool spin on one processor as it does on many, and the worker that ran a task holds the processor
// for the whole spin, while the thread that would post the next task, or destroy the pool, waits for it.
TEST_CASE("ThreadPoolExecutor: on one processor no worker spins whatever spin it is given",
          "[executor][task-queue][pool-spin]") {
    if constexpr (!OneCore::kAvailable) {
        SKIP("threads cannot be pinned on this platform");
    }
    OneCore const core{true};
    REQUIRE(core.pinned());
    REQUIRE(morph::exec::detail::usableProcessors() == 1);
    constexpr int kWorkers = 2;
    // Far longer than the case may take, so that a spin shows as a worker that is not asleep.
    constexpr auto kSettle = 5s;
    std::atomic<int> spins{0};
    PoolOptions options = spinning(std::chrono::hours{1});
    options.maxSpinners = kWorkers;
    options.afterSpin = [&spins] { spins.fetch_add(1); };
    std::atomic<int> ran{0};
    auto const begin = std::chrono::steady_clock::now();
    {
        ThreadPoolExecutor pool{kWorkers, options};
        for (int round = 0; round < 20; ++round) {
            pool.post([&ran] { ran.fetch_add(1); });
            REQUIRE(waitFor([&] { return ran.load() == round + 1; }, kSettle));
            // The worker that ran it went to sleep: it did not spin.
            REQUIRE(waitFor([&] { return pool.sleepingWorkers() == kWorkers; }, kSettle));
        }
        for (int i = 0; i < 200; ++i) {
            pool.post([&ran] { ran.fetch_add(1); });
        }
    }
    CHECK(ran.load() == 220);
    CHECK(spins.load() == 0);
    CHECK(std::chrono::steady_clock::now() - begin < kSettle);
}
