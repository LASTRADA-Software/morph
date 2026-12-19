// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <type_traits>

// `#elifdef` is C++23 preprocessor syntax that nothing else in the tree relies on, so these chains keep `#elif
// defined`.
// NOLINTBEGIN(readability-use-concise-preprocessor-directives)
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#elif defined(_M_ARM64)
#include <intrin.h>
#endif
// NOLINTEND(readability-use-concise-preprocessor-directives)

namespace morph::exec::detail {

/// @brief Converts a 64-bit count that the caller knows fits into `std::size_t`.
///
/// One place for a conversion that is an identity where `std::size_t` is
/// `std::uint64_t` and a narrowing where it is 32 bits (wasm32). A plain cast
/// would be rejected by `-Wuseless-cast` on the first and is required by
/// `-Wconversion` on the second; the template discards whichever branch does
/// not apply, so neither warning sees it.
/// @tparam T An unsigned integer type no wider than 64 bits.
/// @param value The count; must not exceed `SIZE_MAX`.
/// @return @p value as `std::size_t`.
template <std::unsigned_integral T>
[[nodiscard]] constexpr std::size_t toSize(T value) noexcept {
    if constexpr (std::is_same_v<T, std::size_t>) {
        return value;
    } else {
        return static_cast<std::size_t>(value);
    }
}

/// @brief Tells the CPU the calling thread is in a spin-wait loop.
///
/// A relax hint, not `std::this_thread::yield()`: the hint stays in user space,
/// and avoiding the system call is the reason to spin at all. It lowers the
/// loop's power draw and, on a core shared by two hardware threads, hands the
/// sibling the pipeline. Architectures without a known hint make this a no-op;
/// an idle worker's spin is bounded by elapsed time, not by a count of calls,
/// so the hint's cost (about 10 cycles on some CPUs, 140 on others) changes how
/// often the clock is read and not how long the loop runs.
inline void cpuRelax() noexcept {
// NOLINTBEGIN(readability-use-concise-preprocessor-directives): see the include chain above.
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#elif defined(_M_ARM64)
    __yield();
#elif defined(__aarch64__)
    asm volatile("yield" ::: "memory");
#endif
    // NOLINTEND(readability-use-concise-preprocessor-directives)
}

/// @brief Waits for a step another thread has begun and will finish within a
///        few instructions, unless it is preempted there.
///
/// Relaxes first, for twice as long each time, then yields, then sleeps. The
/// sleep is what lets a preempted thread of lower priority run: a yield offers
/// the processor only to threads of at least the caller's priority.
class Backoff {
public:
    /// @brief After a lost race for an index: relaxes, and never enters the
    ///        kernel, because the winner's step is already complete.
    void spin() noexcept {
        for (unsigned i = 0; i < 1U << (_step < kSpinSteps ? _step : kSpinSteps); ++i) {
            cpuRelax();
        }
        if (_step <= kSpinSteps) {
            ++_step;
        }
    }

    /// @brief While another thread's step is unfinished: relaxes, then yields,
    ///        then sleeps.
    void snooze() noexcept {
        if (_step <= kSpinSteps) {
            spin();
        } else if (_step <= kYieldSteps) {
            ++_step;
            std::this_thread::yield();
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds{50});
        }
    }

private:
    static constexpr unsigned kSpinSteps = 6;
    static constexpr unsigned kYieldSteps = 32;
    unsigned _step = 0;
};

/// @brief Unbounded FIFO queue of tasks for any number of pushing and popping
///        threads, with no lock.
///
/// Tasks sit in a linked list of blocks of `kBlockTasks` slots. Two counters
/// only ever grow: the tail index, which a pusher advances to claim a slot, and
/// the head index, which a popper advances to claim a task. The order of the
/// tail advances is the order of the queue.
///
/// Pushing has two steps, `claim()` and `publish()`, so that a pusher can act
/// on the claimed task while the task cannot yet have run. Every claim must be
/// published: the popper that takes the slot waits for it.
///
/// @par Index layout
/// An index counts laps of `kBlockTasks + 1` positions. The first `kBlockTasks`
/// are the slots of that lap's block; the last is the moment in which the
/// thread that claimed the last slot moves the index to the next block, and
/// the others wait. That thread has nothing left to do that can block or throw.
///
/// @par Who may touch a block
/// A thread touches a block only after it advanced an index over one of that
/// block's slots. So a freed block is never dereferenced: a thread still
/// holding its address holds an index that has been passed, and its
/// compare-exchange fails, because indices never repeat.
///
/// @par Who frees a block
/// The popper of its last slot, once every other slot has been read. A popper
/// that is still reading then finds `kDestroy` on its slot and continues from
/// there, so exactly one thread frees the block, after the last of its
/// readers. Pushers are done with the block before their slot can be read:
/// `publish()` is their last access.
///
/// @par Memory order
/// Advancing the tail and reading it are `seq_cst`: `ThreadPoolExecutor` pairs
/// them with a worker's decision to sleep. Everything else is release/acquire:
/// a slot's contents travel from `publish()` to the popper through `kWritten`,
/// and the end of a read to the thread that frees the block through `kRead`.
class TaskQueue {
    struct Block;

public:
    /// Tasks held by one block; a push allocates once per this many tasks.
    static constexpr std::size_t kBlockTasks = 31;

    /// @brief A slot in the queue that its holder must fill with `publish()`.
    class Claim {
        friend class TaskQueue;
        Claim(Block* block, std::size_t offset) noexcept : _block{block}, _offset{offset} {}
        Block* _block;
        std::size_t _offset;
    };

    /// @brief An empty queue, with its first block allocated.
    TaskQueue() : TaskQueue{std::make_unique<Block>()} {}

    TaskQueue(const TaskQueue&) = delete;
    TaskQueue& operator=(const TaskQueue&) = delete;
    TaskQueue(TaskQueue&&) = delete;
    TaskQueue& operator=(TaskQueue&&) = delete;

    /// @brief Destroys the tasks still queued, without running them.
    ///
    /// Waits for a claim that is not published yet. A push that claims its
    /// slot after that races the destruction and is the caller's to prevent.
    ~TaskQueue() {
        std::function<void()> dropped;
        while (tryPop(dropped)) {
            dropped = nullptr;
        }
        std::unique_ptr<Block> const last{_head.block.load(std::memory_order_acquire)};
    }

    /// @brief Takes the next position in the queue.
    ///
    /// From here on the task counts as queued: `size()` includes it, and a
    /// popper may take the slot and wait for `publish()`.
    ///
    /// The one step that can fail is the allocation of the next block, and it
    /// comes before the position is taken: when it throws, the queue is as it
    /// was.
    /// @return The claimed slot.
    /// @throws std::bad_alloc when the next block cannot be allocated.
    [[nodiscard]] Claim claim() {
        Backoff backoff;
        std::unique_ptr<Block> next;
        auto tail = _tail.index.load(std::memory_order_acquire);
        for (;;) {
            // Read after the index: if the exchange below finds the index
            // unchanged, this is that index's block.
            auto* const block = _tail.block.load(std::memory_order_acquire);
            auto const offset = toSize(tail % kLap);
            if (offset == kBlockTasks) {
                backoff.snooze();
                tail = _tail.index.load(std::memory_order_acquire);
                continue;
            }
            if (offset + 1 == kBlockTasks && !next) {
                next = std::make_unique<Block>();
            }
            if (!_tail.index.compare_exchange_weak(tail, tail + 1, std::memory_order_seq_cst,
                                                   std::memory_order_acquire)) {
                backoff.spin();
                continue;
            }
            if (offset + 1 == kBlockTasks) {
                auto* const successor = next.release();
                // The block before the index, so whoever sees the new lap sees
                // its block too.
                _tail.block.store(successor, std::memory_order_release);
                _tail.index.fetch_add(1, std::memory_order_release);
                block->next.store(successor, std::memory_order_release);
            }
            return Claim{block, offset};
        }
    }

    /// @brief Puts @p task into @p claim's slot, where a popper can take it.
    ///
    /// The caller must not touch the queue after this call unless something
    /// else keeps it alive: the task may already have run and ended it.
    /// @param claim The slot, from `claim()`; used once.
    /// @param task The task; left empty.
    static void publish(Claim claim, std::function<void()>& task) noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index, cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): a claim's offset is below kBlockTasks
        auto& slot = claim._block->cells[claim._offset];
        // The slot holds an empty function, so the swap leaves one with the caller.
        slot.task.swap(task);
        // A read-modify-write: the popper of the block's last slot may have set `kDestroy` already.
        slot.state.fetch_or(kWritten, std::memory_order_release);
    }

    /// @brief Takes the oldest task.
    ///
    /// Waits only for a thread that is between two steps: a pusher that
    /// claimed this slot and has not published it, or a thread moving to the
    /// next block.
    /// @param task Receives the task; must be empty on entry.
    /// @return `false` when the queue was empty.
    bool tryPop(std::function<void()>& task) noexcept {
        Backoff backoff;
        auto head = _head.index.load(std::memory_order_acquire);
        for (;;) {
            auto* const block = _head.block.load(std::memory_order_acquire);
            auto const offset = toSize(head % kLap);
            if (offset == kBlockTasks) {
                backoff.snooze();
                head = _head.index.load(std::memory_order_acquire);
                continue;
            }
            if (head >= _tail.index.load(std::memory_order_seq_cst)) {
                return false;
            }
            if (!_head.index.compare_exchange_weak(head, head + 1, std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
                backoff.spin();
                continue;
            }
            if (offset + 1 == kBlockTasks) {
                _head.block.store(waitForNext(*block), std::memory_order_release);
                _head.index.fetch_add(1, std::memory_order_release);
            }
            takeSlot(block, offset, task);
            return true;
        }
    }

    /// @brief How many tasks are queued: claimed, published or not, and not
    ///        yet taken.
    ///
    /// Never less than the number queued at the moment the tail is read: the
    /// head is read before it, so a task taken in between is still counted.
    /// @return The number of tasks, a snapshot.
    [[nodiscard]] std::size_t size() const noexcept {
        auto const head = tasksBefore(_head.index.load(std::memory_order_acquire));
        auto const tail = tasksBefore(_tail.index.load(std::memory_order_seq_cst));
        return toSize(tail - head);
    }

    /// @brief Whether `size()` is zero.
    /// @return `true` when no task is queued.
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

private:
    static constexpr std::uint64_t kLap = kBlockTasks + 1;
    // Where a line is longer than this, two indices sharing one cost throughput and nothing else.
    static constexpr std::size_t kCacheLine = 64;

    // A slot's state bits.
    static constexpr std::uint32_t kWritten = 1;
    static constexpr std::uint32_t kRead = 2;
    static constexpr std::uint32_t kDestroy = 4;

    struct Slot {
        std::function<void()> task;
        std::atomic<std::uint32_t> state{0};
    };

    struct Block {
        std::atomic<Block*> next{nullptr};
        std::array<Slot, kBlockTasks> cells;
    };

    // An index and the block its lap uses, on a cache line of their own: pushers write one and poppers the other.
    struct Position {
        std::atomic<std::uint64_t> index{0};
        std::atomic<Block*> block{nullptr};
        std::array<std::byte, kCacheLine - sizeof(std::atomic<std::uint64_t>) - sizeof(std::atomic<Block*>)> pad{};
    };

    explicit TaskQueue(std::unique_ptr<Block> first) noexcept {
        _head.block.store(first.get(), std::memory_order_relaxed);
        _tail.block.store(first.release(), std::memory_order_relaxed);
    }

    // The tasks an index has passed. The last position of a lap is not a slot, and counts the same as the first of
    // the next lap.
    static constexpr std::uint64_t tasksBefore(std::uint64_t index) noexcept {
        return ((index / kLap) * kBlockTasks) + (index % kLap);
    }

    static Block* waitForNext(Block const& block) noexcept {
        Backoff backoff;
        for (;;) {
            if (auto* const next = block.next.load(std::memory_order_acquire); next != nullptr) {
                return next;
            }
            backoff.snooze();
        }
    }

    static void takeSlot(Block* block, std::size_t offset, std::function<void()>& task) noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index, cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): offset is below kBlockTasks
        auto& slot = block->cells[offset];
        Backoff backoff;
        while ((slot.state.load(std::memory_order_acquire) & kWritten) == 0) {
            backoff.snooze();
        }
        slot.task.swap(task);
        if (offset + 1 == kBlockTasks) {
            freeOnceRead(block, 0);
        } else if ((slot.state.fetch_or(kRead, std::memory_order_acq_rel) & kDestroy) != 0) {
            freeOnceRead(block, offset + 1);
        }
    }

    // Frees `block` once the slots from `first` have been read. Where one has not, its reader is told to continue
    // from the slot after it. The last slot is not asked: its reader is the one that started this.
    static void freeOnceRead(Block* block, std::size_t first) noexcept {
        for (std::size_t i = first; i + 1 < kBlockTasks; ++i) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index, cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): i is below kBlockTasks
            auto& state = block->cells[i].state;
            if ((state.load(std::memory_order_acquire) & kRead) == 0 &&
                (state.fetch_or(kDestroy, std::memory_order_acq_rel) & kRead) == 0) {
                return;
            }
        }
        std::unique_ptr<Block> const done{block};
    }

    // Keeps the head off the line of whatever the owner placed before the queue.
    [[maybe_unused]] std::array<std::byte, kCacheLine> _pad{};
    Position _head;
    Position _tail;
};

}  // namespace morph::exec::detail
