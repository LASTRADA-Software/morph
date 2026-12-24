// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <morph/core/executor.hpp>
#include <stdexcept>
#include <system_error>
#include <thread>

#ifdef __linux__
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#endif

// The sanitizers reserve address space of their own and do not support a fork of a threaded process.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define MORPH_TEST_SANITIZED 1
// NOLINTNEXTLINE(readability-use-concise-preprocessor-directives): the chain opens with `#if`, and `#elifdef` is not in every compiler CI runs
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define MORPH_TEST_SANITIZED 1
#endif
#endif

TEST_CASE("morph::exec::MainThreadExecutor: callback that throws is swallowed and loop continues", "[executor]") {
    morph::exec::MainThreadExecutor exec;
    std::atomic<int> count{0};

    exec.post([] { throw std::runtime_error("boom"); });
    exec.post([&] { count.store(1); });

    exec.runFor(std::chrono::milliseconds(200));
    REQUIRE(count.load() == 1);
}

TEST_CASE("morph::exec::MainThreadExecutor: tasks posted before runFor are all drained", "[executor]") {
    morph::exec::MainThreadExecutor exec;
    constexpr int numTasks = 10;
    std::atomic<int> count{0};

    for (int i = 0; i < numTasks; ++i) {
        exec.post([&] { count.fetch_add(1); });
    }

    exec.runFor(std::chrono::milliseconds(500));
    REQUIRE(count.load() == numTasks);
}

TEST_CASE("morph::exec::ThreadPoolExecutor: destruction runs every task queued before it, then joins", "[executor]") {
    // Post many tasks and immediately destroy the pool: the workers drain the
    // queue before they exit, so the join neither deadlocks nor drops a task
    // that was queued in time.
    std::atomic<int> ran{0};
    {
        morph::exec::ThreadPoolExecutor pool{1};
        for (int i = 0; i < 100; ++i) {
            pool.post([&] {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                ran.fetch_add(1);
            });
        }
    }
    REQUIRE(ran.load() == 100);
}

TEST_CASE("morph::exec::ThreadPoolExecutor: exception in one task does not kill worker", "[executor]") {
    morph::exec::ThreadPoolExecutor pool{1};
    std::atomic<int> afterCount{0};
    constexpr int afterTasks = 5;

    pool.post([] { throw std::runtime_error("worker killer?"); });
    for (int i = 0; i < afterTasks; ++i) {
        pool.post([&] { afterCount.fetch_add(1); });
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    REQUIRE(afterCount.load() == afterTasks);
}

TEST_CASE("morph::exec::ThreadPoolExecutor: non-std::exception throw in one task does not kill worker", "[executor]") {
    morph::exec::ThreadPoolExecutor pool{1};
    std::atomic<int> afterCount{0};
    constexpr int afterTasks = 5;

    pool.post([] { throw 42; });  // NOLINT(hicpp-exception-baseclass) — exercises the catch(...) arm
    for (int i = 0; i < afterTasks; ++i) {
        pool.post([&] { afterCount.fetch_add(1); });
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    REQUIRE(afterCount.load() == afterTasks);
}

// Mutation: have runOnce report a run without running the task, or runFor drop what it dequeued.
TEST_CASE("MainThreadExecutor: runOnce runs one queued task, and runFor runs what is queued before it times out",
          "[executor]") {
    morph::exec::MainThreadExecutor loop;
    CHECK_FALSE(loop.runOnce());
    int ran = 0;
    loop.post([&ran] { ++ran; });
    loop.post([&ran] { ++ran; });
    CHECK(loop.runOnce());
    CHECK(ran == 1);
    loop.runFor(std::chrono::milliseconds{20});
    CHECK(ran == 2);
}

#if defined(__linux__) && !defined(MORPH_TEST_SANITIZED)
// Mutation: let the constructor's exception destroy the started workers (the child ends in std::terminate).
TEST_CASE("morph::exec::ThreadPoolExecutor: a worker that cannot be started reaches the caller as an exception",
          "[executor]") {
    // In a child process, whose address space is limited to a few thread stacks more than it has.
    pid_t const child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        std::size_t pages = 0;
        std::ifstream{"/proc/self/statm"} >> pages;
        constexpr rlim_t kRoom = 128UL * 1024 * 1024;
        rlimit limit{};
        ::getrlimit(RLIMIT_AS, &limit);
        limit.rlim_cur = (static_cast<rlim_t>(pages) * static_cast<rlim_t>(::sysconf(_SC_PAGESIZE))) + kRoom;
        ::setrlimit(RLIMIT_AS, &limit);
        int outcome = 1;
        try {
            morph::exec::ThreadPoolExecutor const pool{512};
        } catch (std::system_error const&) {
            outcome = 0;
        }
        ::_exit(outcome);
    }
    int status = 0;
    REQUIRE(::waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));  // not ended by a signal, as std::terminate does
    CHECK(WEXITSTATUS(status) == 0);
}
#endif
