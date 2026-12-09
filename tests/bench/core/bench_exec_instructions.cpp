// SPDX-License-Identifier: Apache-2.0
//
// Retired instructions per task through the executors: a task posted to the owner's queue and run by its drain, and a
// task posted to the thread pool and run by a worker.
//
// The owner's queue is single-threaded, so Valgrind and the hardware counter measure the same instructions and the
// case is part of the Valgrind run. The pool's workers sleep as soon as the queue is empty (no spin), which keeps
// their instructions to the tasks and the wake-ups; Valgrind serialises the threads, so that case is left out of its
// run and measured by the hardware counter alone, which it needs opened before the pool's threads exist.
//
// The remote execute is swept over the number of calls in flight on a pool of four workers. The pool-bound cases count
// every thread of the process from the first post to the last completion (idle spinning, retried claims and wake-ups
// included), divided by the tasks run: the figure is flat across thread counts when the work is the only cost and
// rises when contention adds to it.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON`, target `morph_bench_exec`.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <latch>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <print>
#include <semaphore>
#include <string>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"

// External linkage, so glaze can mangle the reflected type names.
struct BenchExecPing {
    int x = 0;
};
struct BenchExecPong {
    int y = 0;
};
struct BenchExecModel {
    BenchExecPong execute(BenchExecPing const& action) { return {.y = action.x * 2}; }
};

BRIDGE_REGISTER_MODEL(BenchExecModel, "Bench_ExecModel")
BRIDGE_REGISTER_ACTION(BenchExecModel, BenchExecPing, "Bench_ExecPing")

namespace {

constexpr std::size_t kTasks = 2000;

std::atomic<std::size_t>& ran() {
    static std::atomic<std::size_t> count{0};
    return count;
}

}  // namespace

TEST_CASE("exec benchmark: instructions per task on the owner's queue", "[.benchmark][exec][instructions]") {
    morph::bench::Case bench{"exec", "instructions per task"};
    bench.param("executor", "main thread queue").param("tasks", kTasks);
    morph::bench::recordInstructions(
        bench, "instructions per task posted and run", static_cast<double>(kTasks),
        morph::bench::kDefaultInstructionTolerance, [] { return std::make_unique<morph::exec::MainThreadExecutor>(); },
        [](std::unique_ptr<morph::exec::MainThreadExecutor>& owner) {
            for (std::size_t i = 0; i < kTasks; ++i) {
                owner->post([] { ran().fetch_add(1, std::memory_order_relaxed); });
            }
            owner->drain();
        });
}

// One remote execute is one task on the strand and one on the pool, plus the reply. `calls` of them are issued with at
// most `concurrency` in flight from the calling thread, which sleeps on a semaphore while the window is full.
TEST_CASE("exec benchmark: instructions per remote execute by concurrency",
          "[.benchmark][exec][instructions-threads]") {
    constexpr int kCalls = 20000;
    constexpr int kTrials = 5;
    constexpr std::size_t kPoolThreads = 4;
    for (int const concurrency : {1, 2, 4, 8}) {
        std::vector<double> perCall;
        for (int trial = 0; trial < kTrials; ++trial) {
            std::string why;
            // Opened before the pool: `inherit` reaches only threads created after the counter.
            auto const counter = morph::bench::InstructionCounter::open(why);
            if (!counter) {
                std::println("instructions per execute not measured: {}", why);
                return;
            }
            morph::exec::ThreadPoolExecutor pool{kPoolThreads};
            auto server = std::make_shared<morph::backend::RemoteServer>(pool);
            std::binary_semaphore registered{0};
            std::uint64_t instance = 0;
            server->handle(morph::wire::encode(morph::wire::makeRegister("Bench_ExecModel")),
                           [&](std::string const& reply) {
                               instance = morph::wire::decode(reply).modelId;
                               registered.release();
                           });
            registered.acquire();
            morph::wire::Envelope request;
            request.kind = "execute";
            request.modelId = instance;
            request.modelType = "Bench_ExecModel";
            request.actionType = "Bench_ExecPing";
            request.body = R"({"x":1})";
            std::uint64_t callId = 1;
            std::counting_semaphore<64> window{concurrency};
            std::atomic<int> answered{0};
            std::binary_semaphore finished{0};
            auto const issue = [&](int count) {
                answered.store(0);
                for (int i = 0; i < count; ++i) {
                    window.acquire();
                    request.callId = callId++;
                    server->handle(morph::wire::encode(request), [&, count](std::string const&) {
                        window.release();
                        if (answered.fetch_add(1) + 1 == count) {
                            finished.release();
                        }
                    });
                }
                finished.acquire();
            };
            issue(1000);
            counter->start();
            issue(kCalls);
            perCall.push_back(static_cast<double>(counter->stop()) / kCalls);
        }
        auto const stats = morph::bench::summarize(perCall);
        std::println("concurrency {}: {:.0f} instructions per execute (min {:.0f}, max {:.0f})", concurrency,
                     stats.median, stats.min, stats.max);
        morph::bench::Case bench{"exec", "remote execute"};
        bench.param("concurrency", concurrency).param("threads", kPoolThreads);
        // Over 20 runs of this binary the median of five trials moved by 9% at one call in flight and by 4.5% to 5.2%
        // at two or more, where the pool's workers' wake-ups are spread over more calls.
        bench.instructions("instructions per task", stats.median, "perf", concurrency == 1 ? 0.2 : 0.12);
    }
}
