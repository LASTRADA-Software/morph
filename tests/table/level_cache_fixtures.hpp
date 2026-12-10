// SPDX-License-Identifier: Apache-2.0
//
// A recipe-shaped CellLevelCache and the value, key and change builders around it: the level cache's cost tests
// (tests/table) and its measurements (tests/bench/table) build the same cache.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/core/change_types.hpp>
#include <morph/core/executor.hpp>
#include <morph/table/level_cache.hpp>
#include <morph/table/query.hpp>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "table/table_fixtures.hpp"
#include "table/wide_table_model.hpp"

namespace levelbench {

using namespace morph::table;

using LevelValues = std::vector<std::pair<RowId, std::vector<Cell>>>;

// Twenty cells as the recipe level holds them: ten decimals and ten texts of 4 to 60 characters.
inline std::vector<Cell> recipeLikeValue(std::int64_t key) {
    std::vector<Cell> out;
    out.reserve(20);
    for (std::int64_t column = 0; column < 10; ++column) {
        out.emplace_back(tabletest::dec(std::to_string(((key * 31) + column) % 100000) + ".25"));
    }
    for (std::int64_t column = 0; column < 10; ++column) {
        out.emplace_back(std::string(static_cast<std::size_t>(4 + ((key + column) % 57)), 'a'));
    }
    return out;
}

inline LevelValues recipeLikeValues(std::int64_t first, std::int64_t last) {
    LevelValues out;
    out.reserve(static_cast<std::size_t>(last - first));
    for (auto key = first; key < last; ++key) {
        // Built in place: moving a temporary RowId into the pair makes GCC 15 at -O3 report its string alternative
        // as maybe-uninitialized.
        out.emplace_back(std::piecewise_construct, std::forward_as_tuple(std::in_place_type<std::int64_t>, key),
                         std::forward_as_tuple(recipeLikeValue(key)));
    }
    return out;
}

inline std::vector<RowId> rowKeys(std::int64_t first, std::int64_t last) {
    std::vector<RowId> out;
    for (auto key = first; key < last; ++key) {
        out.emplace_back(key);
    }
    return out;
}

// A recipe-shaped cache whose loads run where `loads` runs them, the loader returning values at once.
inline std::shared_ptr<CellLevelCache> benchCache(morph::exec::IExecutor* loads) {
    LevelCacheOptions options;
    options.records = {"Bench.rows"};
    options.level = "recipe";
    options.columns = bench::recipeColumns();
    options.loads = loads;
    return std::make_shared<CellLevelCache>(std::move(options), [](std::span<RowId const> keys) {
        LevelValues out;
        for (auto const& key : keys) {
            out.emplace_back(key, recipeLikeValue(std::get<std::int64_t>(key)));
        }
        return out;
    });
}

inline morph::effects::Changes keyedChange(std::string record, std::int64_t count) {
    auto const keys = rowKeys(0, count);
    return morph::effects::Changes{.records = {{.record = std::move(record), .keys = changeKeys(keys)}},
                                   .instances = {}};
}

}  // namespace levelbench
