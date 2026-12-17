// SPDX-License-Identifier: Apache-2.0

// The thread pool's queue, and what the pool builds on it: no task lost,
// doubled or reordered, no worker asleep beside a queued task, and a pool that
// may be destroyed as soon as its last task has run.

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <functional>
#include <latch>
#include <memory>
#include <morph/core/detail/task_queue.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "oom_injector.hpp"

namespace {

using namespace std::chrono_literals;
using morph::exec::PoolOptions;
using morph::exec::ThreadPoolExecutor;
using morph::exec::detail::TaskQueue;

// Long enough for a loaded machine under a sanitizer, and only ever spent by a failing case.
constexpr auto kPatience = 60s;

bool waitFor(std::function<bool()> const& pred) {
    auto const begin = std::chrono::steady_clock::now();
    while (!pred()) {
        auto const waited = std::chrono::steady_clock::now() - begin;
        if (waited >= kPatience) {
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
    constexpr int kPushers = 4;
    constexpr int kPoppers = 4;
    constexpr int kEach = 20000;
    TaskQueue queue;
    std::vector<std::atomic<int>> runs(static_cast<std::size_t>(kPushers * kEach));
    std::atomic<int> total{0};
    std::atomic<int> disorder{0};
    std::latch start{kPushers + kPoppers};
    std::vector<std::thread> threads;
    threads.reserve(kPushers + kPoppers);
    for (int p = 0; p < kPushers; ++p) {
        threads.emplace_back([&, p] {
            start.arrive_and_wait();
            for (int i = 0; i < kEach; ++i) {
                push(queue, [&, p, i] { runs[static_cast<std::size_t>((p * kEach) + i)].fetch_add(1); });
            }
        });
    }
    for (int c = 0; c < kPoppers; ++c) {
        threads.emplace_back([&] {
            start.arrive_and_wait();
            while (total.load() < kPushers * kEach) {
                std::function<void()> task;
                if (queue.tryPop(task)) {
                    task();
                    total.fetch_add(1);
                } else {
                    std::this_thread::yield();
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
            for (int i = 0; i < kEach; ++i) {
                push(queue, [&, p, i] {
                    auto& seen = last[static_cast<std::size_t>(p)];
                    disorder.fetch_add(i == seen + 1 ? 0 : 1);
                    seen = i;
                });
            }
        });
    }
    for (int taken = 0; taken < kPushers * kEach;) {
        std::function<void()> task;
        if (queue.tryPop(task)) {
            task();
            ++taken;
        } else {
            std::this_thread::yield();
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
    constexpr int kPosters = 4;
    constexpr int kEach = 5000;
    std::vector<int> last(kPosters, -1);  // touched by the one worker only
    int disorder = 0;
    {
        ThreadPoolExecutor pool{1};
        std::vector<std::thread> posters;
        posters.reserve(kPosters);
        for (int p = 0; p < kPosters; ++p) {
            posters.emplace_back([&, p] {
                for (int i = 0; i < kEach; ++i) {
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
    CHECK(std::ranges::all_of(last, [](int seen) { return seen == kEach - 1; }));
}

// Mutation: drop the look at the queue after a worker registers as idle, and a task stays queued beside a sleeping
// worker.
TEST_CASE("ThreadPoolExecutor: no worker sleeps beside a queued task, whatever the post races",
          "[executor][task-queue][stress]") {
    auto const spin = GENERATE(0us, 5us, 25us);
    // One of each is the sharpest case: nobody else's post or wake can hide a lost one.
    auto const threads = GENERATE(1, 3);
    constexpr int kRounds = 20000;
    std::atomic<int> stuck{0};
    {
        ThreadPoolExecutor pool{static_cast<std::size_t>(threads), spinning(spin)};
        std::vector<std::thread> posters;
        posters.reserve(static_cast<std::size_t>(threads));
        for (int p = 0; p < threads; ++p) {
            posters.emplace_back([&] {
                std::atomic<int> delay{0};
                for (int round = 0; round < kRounds && stuck.load() == 0; ++round) {
                    // The poster waits its task out and posts the next one a varying few nanoseconds later, so the
                    // posts sweep over the worker's way from that task to its sleep.
                    for (int i = 0; i < round % 251; ++i) {
                        delay.fetch_add(1, std::memory_order_relaxed);
                    }
                    std::atomic<bool> ran{false};
                    pool.post([&ran] { ran.store(true); });
                    auto const begin = std::chrono::steady_clock::now();
                    for (int polls = 1; !ran.load(); ++polls) {
                        if (polls % 4096 != 0) {
                            continue;
                        }
                        std::this_thread::yield();
                        if (std::chrono::steady_clock::now() - begin >= kPatience) {
                            stuck.fetch_add(1);
                            // The task refers to this frame, so it has to run before the frame ends; another post
                            // gets the pool going again.
                            pool.post([] {});
                            while (!ran.load()) {
                                std::this_thread::sleep_for(1ms);
                            }
                        }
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
    constexpr int kWorkers = 4;
    ThreadPoolExecutor pool{kWorkers, spinning(spin)};
    for (int round = 0; round < 200; ++round) {
        if (round % 2 == 0) {
            // Every other round starts with the whole pool asleep.
            REQUIRE(waitFor([&] { return pool.sleepingWorkers() == kWorkers; }));
        }
        std::atomic<int> arrived{0};
        std::atomic<int> met{0};
        std::atomic<int> left{0};
        auto const task = [&] {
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
    int ran = 0;
    constexpr int kPools = 300;
    for (int i = 0; i < kPools; ++i) {
        auto pool = std::make_unique<ThreadPoolExecutor>(2, spinning(spin));
        std::latch done{1};
        std::thread poster{[raw = pool.get(), &done, &ran] {
            raw->post([&done, &ran] {
                ++ran;
                done.count_down();
            });
        }};
        done.wait();
        pool.reset();
        poster.join();
    }
    CHECK(ran == kPools);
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
