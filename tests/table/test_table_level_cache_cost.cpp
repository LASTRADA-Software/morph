// SPDX-License-Identifier: Apache-2.0
//
// What the server level cache costs a reader and a batch, as properties that hold or do not: invalidation does not
// wait for a snapshot, and a store copies only the shards it touches.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <future>
#include <latch>
#include <morph/table/level_cache.hpp>
#include <thread>

#include "table/level_cache_fixtures.hpp"
#include "table/table_fixtures.hpp"

using namespace morph::table;
using namespace levelbench;

// Mutation: a snapshot holding a shared lock that stores take exclusively (the calls return after the reader).
TEST_CASE("level cache: invalidation does not wait for a reader", "[table][levels][threads]") {
    auto const cache = benchCache(nullptr);
    morph::table::detail::LevelCacheAccess::store(*cache, recipeLikeValues(0, 5'000));
    // The reader holds its snapshot until the calls have returned, or for ten seconds when they wait for it.
    std::atomic<bool> released{false};
    std::latch holding{1};
    std::promise<void> returned;
    std::thread reader{[&, done = returned.get_future()] {
        auto const snapshot = cache->snapshot();
        holding.count_down();
        static_cast<void>(done.wait_for(std::chrono::seconds{10}));
        released = true;
    }};
    holding.wait();
    cache->invalidate(rowKeys(0, 1'000));
    cache->changed(keyedChange("Bench.rows", 4'096));
    CHECK_FALSE(released.load());
    returned.set_value();
    reader.join();
    CHECK(cache->stats().invalidatedKeys == 4'096);
}

// Mutation: a store copying every shard (256 copies for a batch of 64 keys).
TEST_CASE("level cache: a batch copies only the shards it touches", "[table][levels]") {
    tabletest::ManualExecutor loads;
    auto const cache = benchCache(&loads);
    morph::table::detail::LevelCacheAccess::store(*cache, recipeLikeValues(0, 10'000));
    auto const before = morph::table::detail::LevelCacheAccess::shardCopies(*cache);
    REQUIRE(cache->want(rowKeys(10'000, 10'064), LevelUse::Display));
    tabletest::drain(loads);
    REQUIRE(cache->stats().loadedKeys == 64);
    CHECK(morph::table::detail::LevelCacheAccess::shardCopies(*cache) - before <= 64);
}
