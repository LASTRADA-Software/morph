// SPDX-License-Identifier: Apache-2.0
//
// Key columns across update batches: what a batch copies, that a version someone still reads never changes, and that
// the parts of a text column built when a filter first asks for them are the rows' as they are then.

#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <morph/table/engine.hpp>
#include <morph/table/query.hpp>
#include <morph/table/sort.hpp>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "table/table_fixtures.hpp"

using namespace morph::table;
using morph::table::detail::JobInput;
using morph::table::detail::JobResult;
using morph::table::detail::ViewJob;
using tabletest::dec;
using tabletest::drain;
using tabletest::ManualExecutor;
using tabletest::viewKeys;

namespace {

constexpr auto kAsc = SortDirection::Ascending;

// Counts the keys and folds it makes; the fold lowers case and the sort key is the fold reversed, so a reader that
// took one for the other orders or filters wrongly.
class CountingCollator final : public TextCollator {
public:
    [[nodiscard]] std::string sortKey(std::string_view text) const override {
        ++sortKeys;
        auto const folded = _inner.fold(text);
        return {folded.rbegin(), folded.rend()};
    }
    [[nodiscard]] std::string fold(std::string_view text) const override {
        ++folds;
        if (folds == throwAt) {
            throw std::runtime_error{"collator down"};
        }
        return _inner.fold(text);
    }
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes) -- the calls the cases assert on
    mutable std::atomic<std::int64_t> sortKeys{0};
    mutable std::atomic<std::int64_t> folds{0};
    // The fold that throws, counted from 1; 0 for none.
    std::int64_t throwAt = 0;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    CodePointCollator _inner;
};

std::shared_ptr<KeyColumn const> keysOf(RowSnapshot const& snapshot, std::size_t column, ColumnInfo const& info,
                                        Services const& services, KeyParts parts = KeyParts::all()) {
    auto out = KeyColumn::forColumn(info, services, snapshot.rowCount(), parts);
    buildKeys(snapshot, column, info, services, 0, snapshot.rowCount(), out);
    return std::make_shared<KeyColumn const>(std::move(out));
}

FilterSpec filterOn(std::string const& column, FilterEntry entry) {
    FilterSpec spec;
    spec.columns.emplace(column, ColumnFilter{.combine = Combine::Any, .include = {std::move(entry)}, .exclude = {}});
    return spec;
}

// `rows` rows of two text columns, "a<i>" and "b<i>", and an integer column i.
std::shared_ptr<VectorSource> wordsSource(std::size_t rows) {
    std::vector<std::vector<Cell>> cells;
    cells.reserve(rows);
    for (std::size_t i = 0; i < rows; ++i) {
        cells.push_back(
            {Cell{"a" + std::to_string(i)}, Cell{"b" + std::to_string(i)}, Cell{static_cast<std::int64_t>(i)}});
    }
    return tabletest::makeSource({tabletest::col("a", ColumnKind::Text), tabletest::col("b", ColumnKind::Text),
                                  tabletest::col("n", ColumnKind::Integer)},
                                 std::move(cells));
}

// Runs the job an update of `dirty` starts on a view sorted by every column.
JobResult patch(VectorSource const& source, std::vector<std::shared_ptr<KeyColumn const>> keys,
                std::vector<std::uint32_t> dirty) {
    JobInput input;
    input.snapshot = source.snapshot();
    input.columns.assign(source.columns().begin(), source.columns().end());
    input.keys = std::move(keys);
    input.dirty = std::move(dirty);
    input.previousSnapshot = input.snapshot;
    ViewJob job{std::move(input)};
    REQUIRE(job.step(kNoDeadline, ::core::async::StopToken{}));
    REQUIRE_FALSE(job.failure());
    return job.takeResult();
}

}  // namespace

// Mutation: KeyColumn::version copying the strings' pages, or ViewJob patching a column whose keys read as before.
TEST_CASE("table keys: an update copies the strings of the rows near it, and no column it left alone",
          "[table][keys]") {
    constexpr std::size_t kRows = 10'000;
    constexpr std::size_t kMostCopied = 256;
    auto const source = wordsSource(kRows);
    auto const before = source->snapshot();
    std::vector<std::shared_ptr<KeyColumn const>> keys;
    for (std::size_t column = 0; column < source->columns().size(); ++column) {
        keys.push_back(keysOf(*before, column, source->columns()[column], Services{}));
    }
    source->updateRow(5'000, {Cell{std::string{"changed"}}, Cell{std::string{"b5000"}}, Cell{std::int64_t{5'000}}});
    auto const result = patch(*source, keys, {5'000});

    CHECK(result.keys.at(1) == keys.at(1));
    CHECK(result.keys.at(2) == keys.at(2));
    REQUIRE(result.keys.at(0) != keys.at(0));
    CHECK(result.keys.at(0)->text[5'000] == "changed");
    std::size_t copied = 0;
    for (std::size_t row = 0; row < kRows; ++row) {
        copied += &result.keys.at(0)->text[row] != &keys.at(0)->text[row] ? 1U : 0U;
        copied += &result.keys.at(0)->folded[row] != &keys.at(0)->folded[row] ? 1U : 0U;
    }
    CHECK(copied > 0);
    CHECK(copied <= kMostCopied);
}

// Mutation: PagedKeys::writable handing out a page it took from another version, or `share` handing its ownership on.
TEST_CASE("table keys: every version keeps its values while later ones are patched", "[table][keys]") {
    constexpr std::size_t kRows = 300;
    auto const source = wordsSource(kRows);
    std::vector<std::shared_ptr<RowSnapshot const>> snapshots{source->snapshot()};
    std::vector<std::vector<std::shared_ptr<KeyColumn const>>> versions(1);
    for (std::size_t column = 0; column < 3; ++column) {
        versions.front().push_back(keysOf(*snapshots.front(), column, source->columns()[column], Services{}));
    }
    // The same rows again and again, at both ends of a page and in the last, partly filled one.
    std::array<std::uint32_t, 5> const rows{0, 127, 128, 129, 299};
    for (int round = 0; round < 6; ++round) {
        std::vector<std::uint32_t> dirty;
        for (std::size_t at = static_cast<std::size_t>(round) % 2; at < rows.size(); at += 2) {
            auto const row = rows.at(at);
            source->updateRow(row, {Cell{"A" + std::to_string(round)}, round == 3 ? Cell{} : Cell{std::string{"B"}},
                                    Cell{std::int64_t{round}}});
            dirty.push_back(row);
        }
        versions.push_back(patch(*source, versions.back(), dirty).keys);
        snapshots.push_back(source->snapshot());
    }
    for (std::size_t version = 0; version < versions.size(); ++version) {
        for (std::size_t column = 0; column < 3; ++column) {
            auto const& kept = *versions.at(version).at(column);
            auto const built = keysOf(*snapshots.at(version), column, source->columns()[column], Services{});
            REQUIRE(kept.states == built->states);
            for (std::size_t row = 0; row < kRows; ++row) {
                if (built->states[row] != CellState::Valid) {
                    continue;
                }
                if (column == 2) {
                    REQUIRE(kept.ints[row] == built->ints[row]);
                } else {
                    REQUIRE(kept.text[row] == built->text[row]);
                    REQUIRE(kept.folded[row] == built->folded[row]);
                    REQUIRE(kept.raw[row] == built->raw[row]);
                }
            }
        }
    }
}

// Each kind's key changes to a value that differs only where its own equality or the fold does not see it, and to and
// from the states that store none. Mutations: sameKey comparing decimals with `==`, doubles with `==`, or a text by
// its order alone; take not writing a member of the kind.
TEST_CASE("table keys: a patch keeps the version exactly when the key reads the same", "[table][keys]") {
    struct Change {
        ColumnKind kind;
        Cell from;
        Cell to;
    };
    auto const quantity = [](std::string_view amount, std::string_view factor) {
        return Cell{QuantityCell{.amount = dec(amount), .toCanonical = dec(factor)}};
    };
    auto const change = GENERATE_COPY(
        Change{ColumnKind::Integer, Cell{std::int64_t{1}}, Cell{std::int64_t{2}}},
        Change{ColumnKind::Key, Cell{std::int64_t{1}}, Cell{std::int64_t{2}}},
        Change{ColumnKind::Date, Cell{std::int64_t{1}}, Cell{std::int64_t{2}}},
        Change{ColumnKind::DateTime, Cell{std::int64_t{1}}, Cell{std::int64_t{2}}},
        Change{ColumnKind::Bool, Cell{false}, Cell{true}},
        Change{ColumnKind::Decimal, Cell{dec("1.5")}, Cell{dec("2")}},
        Change{ColumnKind::Decimal, Cell{dec("1.5")}, Cell{dec("1.50")}},
        Change{ColumnKind::Quantity, quantity("1", "1000"), quantity("2", "1000")},
        Change{ColumnKind::Number, Cell{1.0}, Cell{2.0}}, Change{ColumnKind::Number, Cell{0.0}, Cell{-0.0}},
        Change{ColumnKind::Text, Cell{std::string{"same"}}, Cell{std::string{"other"}}},
        Change{ColumnKind::Text, Cell{std::string{"same"}}, Cell{std::string{"SAME"}}},
        Change{ColumnKind::Custom, Cell{std::string{"x"}}, Cell{std::string{"y"}}},
        Change{ColumnKind::Integer, Cell{}, Cell{std::int64_t{0}}},
        Change{ColumnKind::Integer, Cell{std::int64_t{0}}, Cell{std::string{"n/a"}}},
        Change{ColumnKind::Text, Cell{std::string{"a"}}, Cell{}}, Change{ColumnKind::Text, Cell{}, Cell{Unloaded{}}});
    auto const info = tabletest::levelCol("c", change.kind, "slow");
    Services const services;
    auto const keyOf = [&](Cell const& cell) {
        auto out = KeyColumn::forColumn(info, services, 1);
        out.set(0, cell, info, services);
        return out;
    };
    auto const readsAs = [](KeyColumn const& keys, std::size_t row, KeyColumn const& wanted) {
        if (keys.states.at(row) != wanted.states.at(0)) {
            return false;
        }
        if (wanted.states.at(0) != CellState::Valid) {
            return true;
        }
        auto const exact = [&] {
            return keys.exact.at(row) == wanted.exact.at(0) &&
                   keys.exact.at(row).decimalPlaces == wanted.exact.at(0).decimalPlaces;
        };
        return (wanted.ints.empty() || keys.ints.at(row) == wanted.ints.at(0)) && (wanted.exact.empty() || exact()) &&
               (wanted.reals.empty() || std::is_eq(std::strong_order(keys.reals.at(row), wanted.reals.at(0)))) &&
               (wanted.text.empty() || keys.text[row] == wanted.text[0]) &&
               (wanted.folded.empty() || keys.folded[row] == wanted.folded[0]) &&
               (wanted.raw.empty() || keys.raw[row] == wanted.raw[0]);
    };
    auto built = KeyColumn::forColumn(info, services, 3);
    for (std::size_t row = 0; row < 3; ++row) {
        built.set(row, change.from, info, services);
    }
    auto const base = std::make_shared<KeyColumn const>(std::move(built));
    std::array<std::uint32_t, 1> const rows{1};
    CHECK(KeyColumn::patched(base, rows, keyOf(change.from)) == base);
    auto const next = KeyColumn::patched(base, rows, keyOf(change.to));
    REQUIRE(next != base);
    CHECK(readsAs(*next, 0, keyOf(change.from)));
    CHECK(readsAs(*next, 1, keyOf(change.to)));
    CHECK(readsAs(*next, 2, keyOf(change.from)));
    CHECK(readsAs(*base, 1, keyOf(change.from)));
    CHECK(KeyColumn::patched(next, rows, keyOf(change.from)) != next);
}

// A measure's key is two members and a compared cell's is the cell; each is checked through the order it gives.
// Mutation: KeyColumn::take not writing `places`, or `version` not carrying the comparator or the units' factors.
TEST_CASE("table keys: a measure that changes dimension and a compared cell are patched", "[table][keys]") {
    UnitRegistryBuilder units;
    auto const unit = [](std::string id, std::string dimension) {
        auto const name = id;
        return UnitInfo{
            .id = std::move(id), .symbol = name, .dimension = std::move(dimension), .toBase = dec("1"), .decimals = 0};
    };
    REQUIRE(units.add(unit("g", "mass")));
    REQUIRE(units.add(unit("m", "length")));
    auto const registry = std::move(units).build();
    auto const amount = [&](std::string_view value, std::string_view id) {
        return Cell{Measure{.amount = dec(value), .unit = registry->find(id).value()}};
    };
    auto measured = tabletest::col("w", ColumnKind::Measure);
    measured.dimensions = {"mass", "length"};
    auto const source = tabletest::makeSource({measured, tabletest::col("c", ColumnKind::Custom, "byLength")},
                                              {{amount("1", "g"), Cell{std::string{"aaa"}}},
                                               {amount("2", "g"), Cell{std::string{"bb"}}},
                                               {amount("3", "m"), Cell{std::string{"cccc"}}}});
    Services services;
    services.units = registry;
    services.comparators.emplace("byLength", [](Cell const& left, Cell const& right) {
        return std::get<std::string>(left).size() <=> std::get<std::string>(right).size();
    });
    auto const order = [](Engine const& engine) {
        std::vector<std::int64_t> out;
        for (auto const& id : viewKeys(engine)) {
            out.push_back(std::get<std::int64_t>(id));
        }
        return out;
    };
    Engine byMeasure{source, EngineOptions{.services = services}};
    Engine byCell{source, EngineOptions{.services = services}};
    REQUIRE(byMeasure.setSort({SortKey{.column = "w", .dir = kAsc}}));
    REQUIRE(byCell.setSort({SortKey{.column = "c", .dir = kAsc}}));
    CHECK(order(byMeasure) == std::vector<std::int64_t>{0, 1, 2});
    CHECK(order(byCell) == std::vector<std::int64_t>{1, 0, 2});
    source->updateRow(0, {amount("1", "m"), Cell{std::string{"a"}}});
    CHECK(order(byMeasure) == std::vector<std::int64_t>{1, 0, 2});  // a length now, after every mass
    CHECK(order(byCell) == std::vector<std::int64_t>{0, 1, 2});
}

// Mutation: ColumnKeys of a sort naming every part, so a sorted column is folded too.
TEST_CASE("table keys: a sorted text column is not folded, and a filtered one gets no sort key", "[table][keys]") {
    constexpr std::int64_t kRows = 500;
    auto const source = wordsSource(static_cast<std::size_t>(kRows));
    auto const collator = std::make_shared<CountingCollator>();
    EngineOptions const options{.services = Services{.collator = collator}};
    {
        Engine engine{source, options};
        REQUIRE(engine.setSort({SortKey{.column = "a", .dir = kAsc}}));
        CHECK(collator->sortKeys == kRows);
        CHECK(collator->folds == 0);
        REQUIRE(engine.setFilter(filterOn("b", FilterEntry{.contains = "7"})));
        CHECK(collator->sortKeys == kRows);
        CHECK(collator->folds == kRows + 1);  // the column's and the operand's
        source->updateRow(3, {Cell{std::string{"z"}}, Cell{std::string{"y"}}, Cell{std::int64_t{3}}});
        CHECK(collator->sortKeys == kRows + 1);
        CHECK(collator->folds == kRows + 2);
    }
    collator->sortKeys = 0;
    collator->folds = 0;
    // Neither asks what the text is: the cells' states answer them.
    Engine engine{source, options};
    REQUIRE(engine.setFilter(filterOn("a", FilterEntry{.notEmpty = true})));
    CHECK(engine.viewRowCount() == static_cast<std::size_t>(kRows));
    REQUIRE(engine.setFilter(filterOn("a", FilterEntry{.isEmpty = true})));
    CHECK(engine.viewRowCount() == 0);
    CHECK(collator->sortKeys == 0);
    CHECK(collator->folds == 0);
    // Case-sensitive text compares raw strings, which no collator makes.
    REQUIRE(engine.setFilter(filterOn("a", FilterEntry{.contains = "a1", .caseSensitive = true})));
    CHECK(engine.viewRowCount() == 111);
    REQUIRE(engine.setFilter(filterOn("a", FilterEntry{.contains = "A1", .caseSensitive = true})));
    CHECK(engine.viewRowCount() == 0);
    CHECK(collator->folds == 0);
}

// Mutation: Engine::distinctValues not keeping the parts it completed, or ViewJob::patchKeys re-keying only the parts
// the sort needs, which leaves the fold of the old text.
TEST_CASE("table keys: a values list completes a sorted column once and later updates keep it whole",
          "[table][keys][distinct]") {
    constexpr std::int64_t kRows = 500;
    auto const source = wordsSource(static_cast<std::size_t>(kRows));
    auto const collator = std::make_shared<CountingCollator>();
    Engine engine{source, EngineOptions{.services = Services{.collator = collator}}};
    REQUIRE(engine.setSort({SortKey{.column = "a", .dir = kAsc}}));
    auto const list = [&] {
        auto const before = collator->folds.load();
        auto values = engine.distinctValues({.column = "a", .limit = 1000});
        REQUIRE(values);
        return std::pair{std::move(*values), collator->folds.load() - before};
    };
    CHECK(list().second == kRows);
    CHECK(list().second == 0);
    CHECK(collator->sortKeys == kRows);
    source->updateRow(3, {Cell{std::string{"New Text"}}, Cell{std::string{"b"}}, Cell{std::int64_t{3}}});
    auto const [values, folds] = list();
    CHECK(folds == 0);  // the update folded its one row
    ApplyOptions options;
    options.services.collator = collator;
    CHECK(values == *distinctValues(*source, {}, {.column = "a", .limit = 1000}, options));
}

// Mutation: a part completed in place, so one that stops halfway is taken for whole.
TEST_CASE("table keys: a fold that throws halfway leaves the sorted view and its keys as they were",
          "[table][keys][distinct]") {
    auto const source = wordsSource(500);
    auto const collator = std::make_shared<CountingCollator>();
    EngineOptions const options{.services = Services{.collator = collator}};
    Engine engine{source, options};
    REQUIRE(engine.setSort({SortKey{.column = "a", .dir = kAsc}}));
    auto const sorted = viewKeys(engine);
    auto const filter = filterOn("a", FilterEntry{.contains = "A49"});

    collator->throwAt = 200;
    auto const list = engine.distinctValues({.column = "a", .limit = 1000});
    REQUIRE_FALSE(list);
    CHECK(list.error().code == TableErrorCode::ServiceFailed);
    collator->throwAt = collator->folds + 200;
    auto const refused = engine.setFilter(filter);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == TableErrorCode::ServiceFailed);
    CHECK(viewKeys(engine) == sorted);

    REQUIRE(engine.setFilter(filter));
    CHECK(engine.viewRowCount() == 11);
    // An update whose fold throws: the next one re-keys its row too.
    std::vector<TableError> errors;
    engine.onError([&errors](TableError const& error) { errors.push_back(error); });
    collator->throwAt = collator->folds + 1;
    source->updateRow(3, {Cell{std::string{"a49x"}}, Cell{std::string{"b"}}, Cell{std::int64_t{3}}});
    CHECK(errors.size() == 1);
    source->updateRow(4, {Cell{std::string{"a49y"}}, Cell{std::string{"b"}}, Cell{std::int64_t{4}}});
    Engine reference{source, options};
    REQUIRE(reference.setFilter(filter));
    REQUIRE(reference.setSort({SortKey{.column = "a", .dir = kAsc}}));
    CHECK(reference.viewRowCount() == 13);
    CHECK(viewKeys(engine) == viewKeys(reference));
}

// The part a filter adds is built over rows the sort's part was built from some batches ago, one batch of them still
// pending when the filter comes, and over many owner steps. Mutation: ViewJob::buildKeys completing before it patches.
TEST_CASE("table keys: a filter that follows a sort and pending updates reads the rows as they are", "[table][keys]") {
    ManualExecutor owner;
    auto const source = tabletest::syntheticSource(20'000, 5);
    auto const collator = std::make_shared<CountingCollator>();
    Services const services{.collator = collator};
    Engine engine{
        source,
        EngineOptions{
            .owner = &owner, .worker = nullptr, .frameBudget = std::chrono::microseconds{1}, .services = services}};
    REQUIRE(engine.setSort({SortKey{.column = "name", .dir = kAsc}}));
    drain(owner);
    // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp) -- a fixed seed keeps the case reproducible
    std::mt19937 rng{6};
    for (int batch = 0; batch < 3; ++batch) {
        for (int i = 0; i < 50; ++i) {
            auto const row = rng() % 20'000;
            source->updateRow(row, tabletest::syntheticRow(static_cast<std::int64_t>(row), rng));
        }
        if (batch < 2) {
            drain(owner);
        }
    }
    auto const filter = filterOn("name", FilterEntry{.contains = "ETA"});
    REQUIRE(engine.setFilter(filter));
    for (int step = 0; step < 3; ++step) {
        owner.runAll();
    }
    CHECK(engine.pending());  // the fold is still being built, and the rows change again
    source->updateRow(7, tabletest::syntheticRow(7, rng));
    drain(owner);
    Engine reference{source, EngineOptions{.services = services}};
    REQUIRE(reference.setFilter(filter));
    REQUIRE(reference.setSort({SortKey{.column = "name", .dir = kAsc}}));
    CHECK(viewKeys(engine) == viewKeys(reference));
    CHECK(engine.viewRowCount() > 0);
}

// An engine that has been through any sequence of sorts, filters, values lists and updates shows what a new engine
// over the same rows shows.
TEST_CASE("table keys: any history of sorts, filters, lists and updates ends in the view of its rows",
          "[table][keys]") {
    auto const seed = static_cast<std::uint32_t>(GENERATE(Catch::Generators::range(0, 12)));
    // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp) -- fixed seeds keep the case reproducible
    std::mt19937 rng{seed};
    constexpr std::size_t kRows = 700;
    ManualExecutor owner;
    auto const source = tabletest::syntheticSource(kRows, seed + 100);
    auto const collator = std::make_shared<CountingCollator>();
    Services const services{.collator = collator};
    Engine engine{source, EngineOptions{.owner = &owner, .worker = nullptr, .smallTable = 0, .services = services}};
    SortChain sort;
    FilterSpec filter;
    for (int step = 0; step < 40; ++step) {
        switch (rng() % 8) {
            case 0:
                sort = {SortKey{.column = "name", .dir = kAsc}, SortKey{.column = "n", .dir = kAsc}};
                REQUIRE(engine.setSort(sort));
                break;
            case 1:
                sort = {SortKey{.column = "mass", .dir = SortDirection::Descending}};
                REQUIRE(engine.setSort(sort));
                break;
            case 2:
                filter = filterOn("name", FilterEntry{.contains = "ETA"});
                REQUIRE(engine.setFilter(filter));
                break;
            case 3:
                filter = filterOn("name", FilterEntry{.startsWith = "Z", .caseSensitive = true});
                REQUIRE(engine.setFilter(filter));
                break;
            case 4:
                filter = rng() % 2 == 0 ? FilterSpec{} : filterOn("name", FilterEntry{.isEmpty = true});
                REQUIRE(engine.setFilter(filter));
                break;
            case 5: {
                drain(owner);
                auto const values = engine.distinctValues({.column = "name", .limit = 1000});
                REQUIRE(values);
                TableQuery query;
                query.filters = filter;
                ApplyOptions options;
                options.services = services;
                CHECK(*values == *distinctValues(*source, query, {.column = "name", .limit = 1000}, options));
                break;
            }
            default:
                for (std::size_t i = 0; i < 1 + (rng() % 20); ++i) {
                    auto const row = rng() % kRows;
                    source->updateRow(row, tabletest::syntheticRow(static_cast<std::int64_t>(row), rng));
                }
                break;
        }
        if (rng() % 2 == 0) {
            drain(owner);
        }
    }
    drain(owner);
    Engine reference{source, EngineOptions{.services = services}};
    REQUIRE(reference.setFilter(filter));
    REQUIRE(reference.setSort(sort));
    CHECK(viewKeys(engine) == viewKeys(reference));
}
