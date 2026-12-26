// SPDX-License-Identifier: Apache-2.0
//
// Random queries of one table served twice: once with every cell in its source, and once with two of its columns
// behind data levels that load late and fail at times. Once the levels a query reads have loaded, both answer it
// alike; a refusal names the same column for the same reason.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <morph/table/description.hpp>
#include <morph/table/level_cache.hpp>
#include <morph/table/view_cache.hpp>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "table/table_fixtures.hpp"

using namespace morph::table;

namespace {

constexpr std::array<std::string_view, 7> kColumns{"id", "name", "qty", "city", "price", "on", "ghost"};
constexpr std::int64_t kRows = 9;

std::string levelOf(std::string_view column, bool behindLevels) {
    if (column == "ghost") {
        return "nowhere";
    }
    if (!behindLevels) {
        return {};
    }
    if (column == "city") {
        return "place";
    }
    return column == "price" || column == "on" ? "terms" : "";
}

ColumnKind kindOf(std::string_view column) {
    if (column == "id" || column == "qty") {
        return ColumnKind::Integer;
    }
    if (column == "price") {
        return ColumnKind::Decimal;
    }
    return column == "on" ? ColumnKind::Date : ColumnKind::Text;
}

Cell valueOf(std::string_view column, std::int64_t row) {
    if (column == "id") {
        return Cell{row};
    }
    if (column == "name") {
        constexpr std::array<std::string_view, 4> kNames{"open", "Open", "closed", ""};
        std::string_view const name = kNames.at(static_cast<std::size_t>(row) % kNames.size());
        return name.empty() ? Cell{} : Cell{std::string{name}};
    }
    if (column == "qty") {
        return row == 4 ? Cell{std::string{"many"}} : Cell{row % 4};
    }
    if (column == "city") {
        constexpr std::array<std::string_view, 3> kCities{"Rome", "open", "Paris"};
        return row == 2 ? Cell{} : Cell{std::string{kCities.at(static_cast<std::size_t>(row) % kCities.size())}};
    }
    if (column == "price") {
        return row == 6 ? Cell{std::string{"n/a"}}
                        : Cell{morph::math::Rational{row % 5, morph::math::DecimalPlaces{0}}};
    }
    return column == "on" ? Cell{19000 + ((row % 3) * 40)} : Cell{Unloaded{}};
}

// The table, and the caches its levels load through.
struct Table {
    Table(bool behindLevels, std::size_t maxBytes) {
        std::vector<ColumnInfo> infos;
        TableDescription description{.id = "t", .label = "T", .columns = {}, .key = "id"};
        for (std::string_view const column : kColumns) {
            infos.push_back(tabletest::levelCol(std::string{column}, kindOf(column), levelOf(column, behindLevels)));
            description.columns.push_back(
                TableColumn{.info = infos.back(), .label = std::string{column}, .group = {}});
        }
        std::vector<RowId> keys;
        std::vector<std::vector<Cell>> cells;
        for (std::int64_t row = 0; row < kRows; ++row) {
            keys.emplace_back(row);
            std::vector<Cell>& made = cells.emplace_back();
            for (ColumnInfo const& info : infos) {
                made.push_back(info.level.empty() ? valueOf(info.id, row) : Cell{Unloaded{}});
            }
        }
        auto source = std::make_shared<VectorSource>(infos);
        source->setRows(std::move(keys), std::move(cells));
        source->setGroups({{.id = "words", .label = "Words", .columns = {"name", "city"}}});
        served.description = describe(std::move(description));
        served.source = std::move(source);
        if (behindLevels) {
            served.levels.push_back(level("place", {"city"}, maxBytes));
            served.levels.push_back(level("terms", {"price", "on"}, std::size_t{1} << 20U));
        }
        served = detail::pinned(std::move(served));
    }

    std::shared_ptr<CellLevelCache> level(std::string name, std::vector<std::string> const& columns,
                                          std::size_t maxBytes) {
        LevelCacheOptions options;
        options.records = {"T.rows"};
        options.level = std::move(name);
        for (std::string const& column : columns) {
            options.columns.push_back(tabletest::levelCol(column, kindOf(column), options.level));
        }
        options.loads = &loads;
        options.maxBytes = maxBytes;
        options.expectedBytes = 1024;
        return std::make_shared<CellLevelCache>(std::move(options), [this, columns](std::span<RowId const> asked) {
            if (std::exchange(failNext, false)) {
                throw std::runtime_error{"the database is down"};
            }
            std::vector<std::pair<RowId, std::vector<Cell>>> out;
            for (RowId const& key : asked) {
                std::vector<Cell>& cells = out.emplace_back(key, std::vector<Cell>{}).second;
                for (std::string const& column : columns) {
                    cells.push_back(valueOf(column, std::get<std::int64_t>(key)));
                }
            }
            return out;
        });
    }

    ServedTable served;
    tabletest::ManualExecutor loads;
    bool failNext = false;
};

class Queries {
public:
    explicit Queries(std::uint32_t seed) : _random{seed} {}

    // Not a std distribution, whose numbers differ between standard libraries.
    std::size_t below(std::size_t end) { return _random() % end; }

    TableQuery next() {
        TableQuery query;
        for (std::size_t left = below(3); left > 0; --left) {
            query.sort.push_back(
                {.column = column(), .dir = below(2) == 0 ? SortDirection::Ascending : SortDirection::Descending});
        }
        for (std::size_t left = below(3); left > 0; --left) {
            std::string const id = column();
            ColumnFilter filter;
            filter.combine = below(2) == 0 ? Combine::Any : Combine::All;
            fill(filter.include, id);
            fill(filter.exclude, id);
            query.filters.columns[id] = std::move(filter);
        }
        if (below(4) == 0) {
            GroupFilter group{.group = below(8) == 0 ? "nobody" : "words"};
            if (below(3) == 0) {
                group.columns = {below(2) == 0 ? "name" : "city"};
            }
            group.mode = below(2) == 0 ? GroupMode::Columns : GroupMode::Together;
            group.match = ColumnCount{.kind = std::array{ColumnCount::Kind::Any, ColumnCount::Kind::All,
                                                         ColumnCount::Kind::AtLeast, ColumnCount::Kind::Exactly}
                                                  .at(below(4)),
                                      .n = static_cast<std::int64_t>(below(3))};
            fill(group.include, "name");
            query.filters.groups.push_back(std::move(group));
        }
        query.page = {.offset = static_cast<std::int64_t>(below(4)),
                      .limit = static_cast<std::int64_t>(1 + below(12))};
        if (below(3) == 0) {
            query.columns.emplace();
            for (std::size_t left = below(3); left > 0; --left) {
                query.columns->push_back(column());
            }
        }
        if (below(5) == 0) {
            query.keys = keys();
        }
        if (below(4) == 0) {
            query.retain = keys();
        }
        if (below(4) == 0) {
            query.distinct = DistinctRequest{.column = column(), .search = below(3) == 0 ? "o" : ""};
            if (below(5) == 0) {
                query.distinct->group = "words";
                query.distinct->column.clear();
            }
            query.distinct->bucket = std::array{DateBucket::Value, DateBucket::Year, DateBucket::Month}.at(below(3));
        }
        return query;
    }

private:
    std::string column() {
        if (below(40) == 0) {
            return "unknown";
        }
        // The column whose level nobody serves never loads, so few queries read it.
        return std::string{kColumns.at(below(below(8) == 0 ? kColumns.size() : kColumns.size() - 1))};
    }

    std::vector<RowId> keys() {
        std::vector<RowId> out;
        for (std::size_t left = below(4); left > 0; --left) {
            RowId const key{static_cast<std::int64_t>(below(kRows + 2))};
            if (!std::ranges::contains(out, key)) {
                out.push_back(key);
            }
        }
        return out;
    }

    void fill(std::vector<FilterEntry>& into, std::string_view column) {
        for (std::size_t left = below(3); left > 0; --left) {
            FilterEntry entry;
            bool const text = kindOf(column) == ColumnKind::Text;
            std::string value{std::array{"1", "3", "4", "0"}.at(below(4))};
            if (text) {
                value = std::array{"open", "Rome", "s", "P"}.at(below(4));
            } else if (column == "on") {
                value = std::array{"2022-01-08", "2022-02-17", "2022", "2022-03"}.at(below(4));
            }
            switch (below(7)) {
                case 0:
                    entry.eq = value;
                    break;
                case 1:
                    entry.ne = value;
                    break;
                case 2:
                    entry.isEmpty = true;
                    break;
                case 3:
                    entry.notEmpty = true;
                    break;
                case 4:
                    entry.ge = value;
                    break;
                case 5:
                    entry.lt = value;
                    break;
                default:
                    entry.contains = value;
                    break;
            }
            into.push_back(std::move(entry));
        }
    }

    std::mt19937 _random;
};

bool loaded(GenericPage const& page) {
    auto const waits = [](std::string const& level) { return level != "nowhere"; };
    return std::ranges::none_of(page.awaiting, waits) && std::ranges::none_of(page.failed, waits) &&
           std::ranges::none_of(page.unloadedRows,
                                [&](UnloadedRow const& row) { return std::ranges::any_of(row.levels, waits); });
}

}  // namespace

// Mutations: in `viewQueryOf`, leave the filters out (a cached view answers another filter); in `answerQuery`, want no
// level for the rows kept on the page that the filter rejects (their cells never load); in `levelsNeeded`, compile a
// values list's own filter (the list stays partial when that one does not compile).
TEST_CASE("table queries: columns behind levels answer as columns of the source, once loaded",
          "[table][answer][levels]") {
    std::uint32_t const seed = GENERATE(range(1U, 31U));
    CAPTURE(seed);
    Queries queries{seed};
    // A level that holds only a few rows refuses to order by all of them.
    bool const small = seed % 5 == 0;
    Table whole{false, 0};
    Table levels{true, small ? 600 : std::size_t{1} << 20U};
    if (seed % 3 == 0) {
        for (Table* const each : {&whole, &levels}) {
            each->served.mayRead = [](std::string_view column) { return column != "qty"; };
        }
    }
    ViewCache views;
    detail::AnswerContext const cached{.views = &views, .record = "T.rows", .rowScoped = false};
    for (int round = 0; round < 60; ++round) {
        TableQuery query = queries.next();
        CAPTURE(round);
        auto const expected = detail::answerQuery(whole.served, query);
        auto const& context = queries.below(3) == 0 ? detail::AnswerContext{} : cached;
        auto answer = detail::answerQuery(levels.served, query, context);
        for (int attempt = 0; attempt < 20 && answer && !answer->distinct && !loaded(*answer); ++attempt) {
            levels.failNext = queries.below(4) == 0;
            tabletest::drain(levels.loads);
            query.retry = true;
            answer = detail::answerQuery(levels.served, query, context);
        }
        for (int attempt = 0; attempt < 5 && answer && answer->distinct; ++attempt) {
            tabletest::drain(levels.loads);
            query.retry = true;
            answer = detail::answerQuery(levels.served, query, context);
        }
        if (!answer && small && answer.error().code == TableErrorCode::Unavailable) {
            CHECK(answer.error().column == "city");
            continue;
        }
        if (small && answer && !answer->distinct && !loaded(*answer)) {
            continue;  // nor does it hold the rows of a page
        }
        REQUIRE(answer.has_value() == expected.has_value());
        if (!answer) {
            CHECK(answer.error().code == expected.error().code);
            CHECK(answer.error().column == expected.error().column);
            continue;
        }
        CHECK(answer->distinct == expected->distinct);
        CHECK(answer->columns == expected->columns);
        CHECK(answer->keys == expected->keys);
        CHECK(answer->total == expected->total);
        CHECK(answer->indices == expected->indices);
        CHECK(answer->unmatched == expected->unmatched);
        CHECK(answer->undecided == expected->undecided);
        CHECK(answer->viewRevision == expected->viewRevision);
        CHECK(std::ranges::equal(answer->rows, expected->rows, [](GenericRow const& one, GenericRow const& other) {
            return std::ranges::equal(one, other, tabletest::sameCell);
        }));
    }
}
