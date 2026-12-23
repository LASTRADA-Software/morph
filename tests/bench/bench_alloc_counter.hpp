// SPDX-License-Identifier: Apache-2.0
//
// A process-wide heap allocation counter for the benchmarks that report allocations per operation.
//
// Including this header replaces the global `operator new` and `operator delete` of the program, so it must be
// included from exactly one translation unit of a binary, and only by a binary whose job is to count: the replacement
// is process-wide and would perturb any other benchmark sharing the executable. Counting is off until `start()`, and
// `stop()` returns what was allocated since: allocations on every thread of the process are counted, a worker pool's
// included, which is what a cross-thread path needs. Deallocations are not counted. Formatting a record allocates, so
// a benchmark writes its records after `stop()`.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

namespace morph::bench {

/// What a counting window saw.
struct AllocCount {
    std::uint64_t allocations = 0;  ///< Calls to `operator new`.
    std::uint64_t bytes = 0;        ///< Bytes requested by those calls.
    std::uint64_t inBand = 0;       ///< Those calls whose size lay in the window's band.
};

/// A size range, both ends inclusive. A test that gives a value a size no other allocation has counts the copies of
/// that value by counting the allocations in its band, which no interleaving of threads can move.
struct AllocBand {
    std::size_t min = 1;  ///< Smallest size counted.
    std::size_t max = 0;  ///< Largest size counted; below `min`, the band is empty.
};

namespace detail {

// A function-local static of atomics: first use allocates nothing, which the allocation hook requires.
struct AllocState {
    std::atomic<bool> counting{false};
    std::atomic<std::uint64_t> allocations{0};
    std::atomic<std::uint64_t> bytes{0};
    std::atomic<std::uint64_t> inBand{0};
    std::atomic<std::size_t> bandMin{1};
    std::atomic<std::size_t> bandMax{0};
};

inline AllocState& allocState() {
    static AllocState state;
    return state;
}

inline void noteAllocation(std::size_t size) {
    AllocState& state = allocState();
    if (state.counting.load(std::memory_order_relaxed)) {
        state.allocations.fetch_add(1, std::memory_order_relaxed);
        state.bytes.fetch_add(size, std::memory_order_relaxed);
        if (size >= state.bandMin.load(std::memory_order_relaxed) &&
            size <= state.bandMax.load(std::memory_order_relaxed)) {
            state.inBand.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

}  // namespace detail

/// Opens a counting window: zeroes the counters and starts counting every allocation of the process.
/// @param band Sizes counted in `AllocCount::inBand` as well; empty by default.
inline void startAllocCount(AllocBand band = {}) {
    detail::AllocState& state = detail::allocState();
    state.allocations.store(0, std::memory_order_relaxed);
    state.bytes.store(0, std::memory_order_relaxed);
    state.inBand.store(0, std::memory_order_relaxed);
    state.bandMin.store(band.min, std::memory_order_relaxed);
    state.bandMax.store(band.max, std::memory_order_relaxed);
    state.counting.store(true, std::memory_order_seq_cst);
}

/// Closes the window.
/// @return The allocations and bytes counted since `startAllocCount`.
inline AllocCount stopAllocCount() {
    detail::AllocState& state = detail::allocState();
    state.counting.store(false, std::memory_order_seq_cst);
    return {.allocations = state.allocations.load(std::memory_order_relaxed),
            .bytes = state.bytes.load(std::memory_order_relaxed),
            .inBand = state.inBand.load(std::memory_order_relaxed)};
}

}  // namespace morph::bench

// The replacement allocation functions live here on purpose: each benchmark binary includes this header from one
// translation unit only, and a replacement must be a non-inline definition.
// NOLINTBEGIN(misc-definitions-in-headers)
// NOLINTNEXTLINE(misc-new-delete-overloads)
void* operator new(std::size_t size) {
    std::size_t const request = size == 0 ? 1 : size;
    ::morph::bench::detail::noteAllocation(request);
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)
    void* block = std::malloc(request);
    if (block == nullptr) {
        throw std::bad_alloc{};
    }
    return block;
}

// NOLINTNEXTLINE(misc-new-delete-overloads)
void* operator new[](std::size_t size) { return ::operator new(size); }

void operator delete(void* block) noexcept {
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)
    std::free(block);
}
void operator delete(void* block, std::size_t /*size*/) noexcept { ::operator delete(block); }
void operator delete[](void* block) noexcept { ::operator delete(block); }
void operator delete[](void* block, std::size_t /*size*/) noexcept { ::operator delete(block); }
// NOLINTEND(misc-definitions-in-headers)
