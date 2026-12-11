// SPDX-License-Identifier: Apache-2.0
//
// What it costs to drain an offline backlog of 100, 1,000 and 10,000 items: the time, and how often the queue reaches
// for the disk to do it, for each queue implementation.
//
// A `SyncWorker` replays every queued item and acknowledges it with `markDone`, so a drain is the queue's `drain`, one
// replay and one acknowledgement per item. "drain" is that, with every replay accepted. "drain after one rejection per
// item" first runs a pass in which every item is refused once, which charges the item an attempt through
// `setAttempts`, and measures that pass: for the file queue it shows how many bytes a charged attempt writes.
// "enqueue" fills the queue the drain starts from, with and without a depth bound.
//
// Disk work is counted from outside the queues. `fsync` and `fdatasync` are defined in this binary, count their calls
// and forward to the C library, so a queue's own calls and the SQLite library's both land here and the figure is
// syncs to the file system per item. The file queue's writes go through the injectable file-I/O primitives, whose
// `fwrite` is wrapped to count the bytes written. Those counts are exact and are recorded as counts. Wall times are
// distributions over repeated drains where a drain is short enough to repeat and a single sample where it is not.
//
// `MORPH_BENCH_OFFLINE_ITEMS` caps the largest backlog measured; without it the run takes minutes.
//
// The files live under `MORPH_BENCH_OFFLINE_DIR` when it is set and under the system temporary directory otherwise: a
// time that includes syncs depends on the file system holding them, so a figure is comparable only on one directory.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON -DMORPH_BUILD_OFFLINE_SQLITE=ON`, target `morph_bench_offline_drain`.

#include <dlfcn.h>
#include <unistd.h>

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <morph/core/file_io_ops.hpp>
#include <morph/offline/file_offline_queue.hpp>
#include <morph/offline/offline_queue.hpp>
#include <morph/offline/sqlite_offline_queue.hpp>
#include <morph/offline/sync_worker.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"
#include "test_support.hpp"

namespace {

std::atomic<std::uint64_t>& syncCalls() {
    static std::atomic<std::uint64_t> calls{0};
    return calls;
}

using SyncFunction = int (*)(int);

// The C library's definition of @p name. dlsym returns an object pointer, and its bytes are copied into the function
// pointer: GCC reports a cast between the two as conditionally supported, and clang-tidy refuses a bit_cast.
SyncFunction nextDefinition(char const* name) {
    void const* const symbol = dlsym(RTLD_NEXT, name);
    SyncFunction function = nullptr;
    static_assert(sizeof(function) == sizeof(symbol));
    std::memcpy(static_cast<void*>(&function), static_cast<void const*>(&symbol), sizeof(function));
    return function;
}

}  // namespace

// Defined here so that every `fsync` and `fdatasync` the process makes, the SQLite library's included, is counted;
// each forwards to the next definition, the C library's.
extern "C" {
int fsync(int fd) {
    syncCalls().fetch_add(1, std::memory_order_relaxed);
    static auto* const real = nextDefinition("fsync");
    return real(fd);
}

// NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name)
int fdatasync(int fd) {
    syncCalls().fetch_add(1, std::memory_order_relaxed);
    static auto* const real = nextDefinition("fdatasync");
    return real(fd);
}
}

namespace {

namespace offline = ::morph::offline;

constexpr std::size_t kPayloadBytes = 256;

std::filesystem::path benchDirectory() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread exists.
    char const* const configured = std::getenv("MORPH_BENCH_OFFLINE_DIR");
    auto const base =
        configured != nullptr ? std::filesystem::path{configured} : std::filesystem::temp_directory_path();
    auto const directory = base / std::format("morph-bench-offline-{}", ::getpid());
    std::filesystem::create_directories(directory);
    return directory;
}

// The largest backlog measured: `MORPH_BENCH_OFFLINE_ITEMS` when set, so a short run can leave out the 10,000-item
// backlogs, whose syncing queues take minutes.
std::size_t largestBacklog() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread exists.
    char const* const configured = std::getenv("MORPH_BENCH_OFFLINE_ITEMS");
    return configured != nullptr ? static_cast<std::size_t>(std::strtoull(configured, nullptr, 10))
                                 : std::size_t{10000};
}

std::string payloadOf(std::size_t index) {
    std::string payload = std::format("item-{:06}-", index);
    payload.resize(kPayloadBytes, 'x');
    return payload;
}

// One queue implementation, as a name, the parameters it is recorded under and how to open it on a fresh file.
struct Backend {
    std::string name;
    std::string synchronous;
    std::function<std::unique_ptr<offline::IOfflineQueue>(std::filesystem::path const&, std::optional<std::size_t>,
                                                          std::atomic<std::uint64_t>& bytesWritten)>
        open;
};

std::vector<Backend> backends() {
    auto const countedWrites = [](std::atomic<std::uint64_t>& bytesWritten) {
        ::morph::core::FileIoOps ops;
        ops.fwrite = [&bytesWritten](void const* buffer, std::size_t size, std::FILE* file) {
            bytesWritten.fetch_add(size, std::memory_order_relaxed);
            return std::fwrite(buffer, 1, size, file);
        };
        return ops;
    };
    return {
        {.name = "memory",
         .synchronous = "none",
         .open = [](auto const&, auto maxDepth, auto&) -> std::unique_ptr<offline::IOfflineQueue> {
             return std::make_unique<offline::InMemoryOfflineQueue>(::morph::testing::inlineOwner(), maxDepth);
         }},
        {.name = "file",
         .synchronous = "every item",
         .open = [countedWrites](auto const& path, auto maxDepth,
                                 auto& bytesWritten) -> std::unique_ptr<offline::IOfflineQueue> {
             return std::make_unique<offline::FileOfflineQueue>(::morph::testing::inlineOwner(), path,
                                                                countedWrites(bytesWritten), maxDepth);
         }},
        {.name = "sqlite",
         .synchronous = "normal",
         .open = [](auto const& path, auto maxDepth, auto&) -> std::unique_ptr<offline::IOfflineQueue> {
             return std::make_unique<offline::SqliteOfflineQueue>(::morph::testing::inlineOwner(), path, maxDepth,
                                                                  ::morph::core::FileIoOps{},
                                                                  offline::SqliteOfflineQueue::Synchronous::normal);
         }},
        {.name = "sqlite",
         .synchronous = "full",
         .open = [](auto const& path, auto maxDepth, auto&) -> std::unique_ptr<offline::IOfflineQueue> {
             return std::make_unique<offline::SqliteOfflineQueue>(::morph::testing::inlineOwner(), path, maxDepth,
                                                                  ::morph::core::FileIoOps{},
                                                                  offline::SqliteOfflineQueue::Synchronous::full);
         }},
    };
}

// What a stretch of work did to the disk.
struct DiskWork {
    double milliseconds = 0.0;
    std::uint64_t syncs = 0;
    std::uint64_t bytesWritten = 0;
};

class Window {
public:
    explicit Window(std::atomic<std::uint64_t> const& bytesWritten)
        : _bytesWritten{bytesWritten},
          _syncs{syncCalls().load()},
          _bytes{bytesWritten.load()},
          _began{std::chrono::steady_clock::now()} {}

    [[nodiscard]] DiskWork end() const {
        return {.milliseconds =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _began).count(),
                .syncs = syncCalls().load() - _syncs,
                .bytesWritten = _bytesWritten.load() - _bytes};
    }

private:
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): a window never outlives the counter it reads.
    std::atomic<std::uint64_t> const& _bytesWritten;
    std::uint64_t _syncs;
    std::uint64_t _bytes;
    std::chrono::steady_clock::time_point _began;
};

struct Run {
    std::unique_ptr<offline::IOfflineQueue> queue;
    std::filesystem::path path;
};

// How many times a backlog is filled and drained: one of 1,000 syncing items or more is long enough to be one sample.
int runsFor(std::size_t items) { return items >= 1000 ? 1 : 3; }

std::size_t drainOnce(offline::IOfflineQueue& queue, std::function<bool(std::string const&)> replay) {
    offline::SyncWorker worker{::morph::testing::inlineOwner(), queue, std::move(replay)};
    auto const result = ::morph::testing::awaitAnswer(
        [&](::morph::exec::IExecutor& reply) { return worker.run(reply); }, std::chrono::minutes{10});
    return static_cast<std::size_t>(result.successful + result.failed);
}

void tag(morph::bench::Case& bench, Backend const& backend, std::size_t items) {
    bench.param("queue", backend.name).param("synchronous", backend.synchronous).param("items", items);
}

}  // namespace

TEST_CASE("offline benchmark: filling and draining a backlog", "[.benchmark][offline]") {
    auto const directory = benchDirectory();
    std::atomic<std::uint64_t> bytesWritten{0};
    int fileNumber = 0;
    auto const freshPath = [&] { return directory / std::format("queue-{}.db", ++fileNumber); };
    auto const fill = [&](offline::IOfflineQueue& queue, std::size_t items) {
        for (std::size_t i = 0; i < items; ++i) {
            static_cast<void>(queue.enqueue(payloadOf(i)));
        }
    };
    auto const recordDisk = [&](morph::bench::Case& bench, Backend const& backend, DiskWork const& work,
                                std::size_t items) {
        bench.count("syncs per item", static_cast<double>(work.syncs) / static_cast<double>(items));
        if (backend.name == "file") {
            bench.count("bytes written per item", static_cast<double>(work.bytesWritten) / static_cast<double>(items),
                        "bytes");
        }
    };

    for (auto const& backend : backends()) {
        for (std::size_t const items : {std::size_t{100}, std::size_t{1000}, std::size_t{10000}}) {
            if (items > largestBacklog()) {
                continue;
            }
            auto const asItems = static_cast<double>(items);

            // Fill a queue and drain it, every replay accepted. The queue the fill leaves is the one drained.
            std::vector<double> enqueueMicros;
            std::vector<double> drainMillis;
            std::vector<double> itemsPerSecond;
            DiskWork enqueued;
            DiskWork drained;
            for (int run = 0; run < runsFor(items); ++run) {
                auto queue = backend.open(freshPath(), std::nullopt, bytesWritten);
                Window const enqueueWindow{bytesWritten};
                fill(*queue, items);
                enqueued = enqueueWindow.end();
                Window const drainWindow{bytesWritten};
                auto const replayed = drainOnce(*queue, [](std::string const&) { return true; });
                drained = drainWindow.end();
                REQUIRE(replayed == items);
                REQUIRE(queue->size() == 0);
                enqueueMicros.push_back(enqueued.milliseconds * 1000.0 / asItems);
                drainMillis.push_back(drained.milliseconds);
                itemsPerSecond.push_back(asItems * 1000.0 / drained.milliseconds);
            }
            {
                morph::bench::Case bench{"offline", "enqueue a backlog"};
                tag(bench, backend, items);
                bench.param("depth bound", "none");
                bench.time("time per item", enqueueMicros, "us");
                recordDisk(bench, backend, enqueued, items);
            }
            {
                morph::bench::Case bench{"offline", "drain a backlog"};
                tag(bench, backend, items);
                bench.time("time", drainMillis, "ms");
                bench.rate("items per second", itemsPerSecond);
                recordDisk(bench, backend, drained, items);
            }
            std::println(
                "{:<7} {:<10} {:>5} items: enqueue {:.1f} us per item, {:.2f} syncs per item; drain {:.1f} ms, "
                "{:.2f} syncs per item",
                backend.name, backend.synchronous, items, morph::bench::summarize(enqueueMicros).median,
                static_cast<double>(enqueued.syncs) / asItems, morph::bench::summarize(drainMillis).median,
                static_cast<double>(drained.syncs) / asItems);

            // Enqueue under a depth bound the queue never reaches. Where an enqueue costs a sync the bound's own cost
            // is lost in it, so only the queues that do not sync per enqueue are measured.
            if (backend.name == "memory" || backend.synchronous == "normal") {
                std::vector<double> boundedMicros;
                DiskWork bounded;
                for (int run = 0; run < runsFor(items); ++run) {
                    auto queue = backend.open(freshPath(), items * 2, bytesWritten);
                    Window const window{bytesWritten};
                    fill(*queue, items);
                    bounded = window.end();
                    boundedMicros.push_back(bounded.milliseconds * 1000.0 / asItems);
                }
                morph::bench::Case bench{"offline", "enqueue a backlog"};
                tag(bench, backend, items);
                bench.param("depth bound", "set");
                bench.time("time per item", boundedMicros, "us");
                recordDisk(bench, backend, bounded, items);
                std::println("{:<7} {:<10} {:>5} items: bounded enqueue {:.1f} us per item", backend.name,
                             backend.synchronous, items, morph::bench::summarize(boundedMicros).median);
            }

            // One refused replay per item: each is charged an attempt and stays queued.
            if (items <= 1000) {
                auto queue = backend.open(freshPath(), std::nullopt, bytesWritten);
                fill(*queue, items);
                Window const window{bytesWritten};
                auto const charged = drainOnce(*queue, [](std::string const&) { return false; });
                auto const work = window.end();
                REQUIRE(charged == items);
                REQUIRE(queue->size() == items);
                morph::bench::Case bench{"offline", "drain after one rejection per item"};
                tag(bench, backend, items);
                bench.param("payload bytes", kPayloadBytes);
                bench.time("time", {work.milliseconds}, "ms");
                recordDisk(bench, backend, work, items);
                std::println(
                    "{:<7} {:<10} {:>5} items: refuse {:.1f} ms, {:.2f} syncs per item, {:.0f} bytes per item",
                    backend.name, backend.synchronous, items, work.milliseconds,
                    static_cast<double>(work.syncs) / asItems, static_cast<double>(work.bytesWritten) / asItems);
            }
        }
    }
    std::filesystem::remove_all(directory);
}

// Retired instructions per item of a backlog of 200 items, filled and then drained with every replay accepted, for the
// in-memory queue, the file queue and the SQLite queue at `synchronous = normal`. The queue is opened before the
// counted region, so the figure is the enqueue or the drain alone: user-space instructions, which leave out the
// kernel's part of every write and sync.
TEST_CASE("offline benchmark: instructions per item enqueued and drained", "[.benchmark][offline][instructions]") {
    constexpr std::size_t kItems = 200;
    // SQLite's page cache and the file queue's buffers move a drain by up to 0.7% between runs under Valgrind.
    constexpr morph::bench::InstructionTolerance kBand{.perf = 0.02, .callgrind = 0.02};
    auto const directory = benchDirectory();
    std::atomic<std::uint64_t> bytesWritten{0};
    int fileNumber = 0;
    for (auto const& backend : backends()) {
        if (backend.synchronous == "full") {
            continue;
        }
        morph::bench::Case bench{"offline", "instructions per item"};
        tag(bench, backend, kItems);
        auto const open = [&] {
            return backend.open(directory / std::format("instructions-{}.db", ++fileNumber), std::nullopt,
                                bytesWritten);
        };
        auto const fill = [](offline::IOfflineQueue& queue) {
            for (std::size_t i = 0; i < kItems; ++i) {
                static_cast<void>(queue.enqueue(payloadOf(i)));
            }
        };
        morph::bench::recordInstructions(bench, "instructions per item enqueued", static_cast<double>(kItems), kBand,
                                         open, [&](auto& queue) { fill(*queue); });
        morph::bench::recordInstructions(
            bench, "instructions per item drained", static_cast<double>(kItems), kBand,
            [&] {
                auto queue = open();
                fill(*queue);
                return queue;
            },
            [](auto& queue) {
                if (drainOnce(*queue, [](std::string const&) { return true; }) != kItems) {
                    std::abort();
                }
            });
    }
    std::filesystem::remove_all(directory);
}
