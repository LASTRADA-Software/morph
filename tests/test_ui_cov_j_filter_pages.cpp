// SPDX-License-Identifier: Apache-2.0

// The filter menu's apply over a values list that is only partly loaded: the rest is paged to be named, and a failed
// or late page is refused or dropped without a filter being written.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/reactive/runtime.hpp>
#include <morph/table/data_source.hpp>
#include <morph/table/filter.hpp>
#include <morph/table/query.hpp>
#include <morph/testing/step_executor.hpp>
#include <morph/ui/table_filter_menu.hpp>
#include <morph/ui/table_rows.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_table_support.hpp"

namespace {

namespace ui = morph::ui;
namespace table = morph::table;
using DistinctReply = std::expected<table::DistinctValues, table::TableError>;
using Pending = morph::async::Completion<DistinctReply>::Promise;

// Rows that hold each values request open until the case answers it.
class HeldRows final : public ui::TableRows {
public:
    explicit HeldRows(morph::exec::IExecutor& owner) : _owner{&owner} {}

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): a test double the test steers directly.
    std::vector<table::DistinctRequest> requests;
    std::vector<Pending> held;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

    [[nodiscard]] ui::TableTotal total() const override { return {}; }
    [[nodiscard]] std::optional<ui::TableRowRef> row(std::int64_t) const override { return std::nullopt; }
    [[nodiscard]] table::UnloadedLevels unloadedLevels(std::int64_t) const override { return {}; }
    void visible(std::int64_t, std::int64_t, std::span<std::string const>) override {}
    morph::async::Completion<std::expected<std::vector<table::RowId>, table::TableError>> keysOf(
        std::int64_t, std::int64_t) override {
        return morph::async::Completion<std::expected<std::vector<table::RowId>, table::TableError>>::makeSettleable(
                   _owner)
            .first;
    }
    void locateRow(table::RowId, ::core::async::StopToken, std::function<void(ui::RowLocation const&)>) override {}
    morph::async::Completion<std::expected<std::vector<ui::FetchedRow>, table::TableError>> fetchRows(
        std::vector<table::RowId>, std::vector<std::string>) override {
        return morph::async::Completion<std::expected<std::vector<ui::FetchedRow>, table::TableError>>::makeSettleable(
                   _owner)
            .first;
    }
    std::expected<void, table::TableError> setSort(ui::SortChain) override { return {}; }
    std::expected<void, table::TableError> setFilter(table::FilterSpec) override { return {}; }
    morph::async::Completion<DistinctReply> distinctValues(table::DistinctRequest request) override {
        requests.push_back(std::move(request));
        auto [completion, promise] = morph::async::Completion<DistinctReply>::makeSettleable(_owner);
        held.push_back(std::move(promise));
        return std::move(completion);
    }
    [[nodiscard]] ui::TableCountsView counts() const override { return {}; }
    [[nodiscard]] ui::RowStates& states() override { return _states; }
    [[nodiscard]] ui::RowStates const& states() const override { return _states; }
    void moveKey(table::RowId const&, table::RowId const&) override {}
    void onChange(std::function<void(table::ViewChange const&)>) override {}

private:
    morph::exec::IExecutor* _owner;
    ui::RowStates _states;
};

DistinctReply listing(std::vector<std::string> const& names) {
    table::DistinctValues out;
    for (std::string const& name : names) {
        out.values.push_back(table::DistinctValue{.text = name, .operand = name, .count = 1});
    }
    out.distinct = static_cast<std::int64_t>(names.size());
    return out;
}

// The values and only a lower bound of their number.
DistinctReply atLeast(std::vector<std::string> const& names) {
    DistinctReply out = listing(names);
    out->distinctKind = table::TotalKind::AtLeast;
    return out;
}

DistinctReply failure(std::string const& why) {
    return std::unexpected(
        table::TableError{.code = table::TableErrorCode::ServiceFailed, .column = {}, .message = why});
}

struct Rig {
    morph::testing::StepExecutor owner;
    morph::reactive::Runtime runtime{owner};
    HeldRows rows{owner};
    table::FilterSpec spec;
    std::vector<table::FilterSpec> applied;
    ui::FilterMenu menu{runtime};
    ui::FilterMenuHost host;
    bool withRows = true;

    explicit Rig(bool listsValues = true) : withRows{listsValues} {
        host.rows = [this]() -> ui::TableRows* { return withRows ? &rows : nullptr; };
        host.filters = [this] { return spec; };
        host.apply = [this](table::FilterSpec next) {
            applied.push_back(next);
            spec = std::move(next);
            return true;
        };
        host.touch = [] {};
        host.format = [held = morph::ui::testing::formatFor("en")]() -> morph::ui::FormatContext const& {
            return held;
        };
        menu.setHost(host);
    }
    void settle() { owner.runAll(); }
    void open(std::string const& column, table::ColumnKind kind = table::ColumnKind::Text,
              std::vector<table::ValueLabel> labels = {}) {
        ui::FilterTarget target;
        target.column = column;
        target.label = column;
        target.shown = table::TableColumn{.info = {.id = column, .kind = kind}, .label = column};
        target.shown.display.labels = std::move(labels);
        menu.open(std::move(target));
        settle();
    }
    void openGroup(std::vector<std::string> columns) {
        ui::FilterTarget target;
        target.group = "g";
        target.columns = std::move(columns);
        target.label = "g";
        target.shown = table::TableColumn{.info = {.id = "g", .kind = table::ColumnKind::Text}, .label = "g"};
        menu.open(std::move(target));
        settle();
    }
    void answer(std::size_t index, DistinctReply reply) {
        held.at(index).resolve(std::move(reply));
        settle();
    }
    std::vector<Pending>& held = rows.held;
};

}  // namespace

namespace {

// Opens the menu on a list of a, b and c, narrows it to "b" and unticks what the search shows, then applies: the
// menu asks for every value the search matches, and that request is the last one held.
void applyUnderSearch(Rig& rig) {
    rig.open("name");
    rig.answer(0, listing({"a", "b", "c"}));
    rig.menu.search("b");
    rig.settle();
    rig.answer(1, listing({"b"}));
    rig.menu.tickAll(false);
    rig.menu.apply();
    rig.settle();
}

}  // namespace

TEST_CASE("covj filter menu: applying under a search pages what it matches, and a failed page is refused",
          "[covj][ui][table][filter_menu]") {
    Rig rig;
    applyUnderSearch(rig);
    REQUIRE(rig.held.size() == 3);
    rig.held.back().resolve(std::unexpected(
        table::TableError{.code = table::TableErrorCode::ServiceFailed, .column = {}, .message = "gone"}));
    rig.settle();
    CHECK(rig.applied.empty());
    CHECK(rig.menu.state().open);
    CHECK(rig.menu.note().contains("gone"));
}

TEST_CASE("covj filter menu: the pages of an apply that the menu closed on are dropped",
          "[covj][ui][table][filter_menu]") {
    Rig rig;
    applyUnderSearch(rig);
    REQUIRE(rig.held.size() == 3);
    rig.menu.close();
    rig.held.back().resolve(listing({"b"}));
    rig.settle();
    CHECK(rig.applied.empty());
    CHECK_FALSE(rig.menu.state().open);
}

TEST_CASE("covj filter menu: the pages of an apply that finish while the menu is open write the filter",
          "[covj][ui][table][filter_menu]") {
    Rig rig;
    applyUnderSearch(rig);
    REQUIRE(rig.held.size() == 3);
    rig.held.back().resolve(listing({"b"}));
    rig.settle();
    // Under a search the list does not hold every value, so the ticks are checked against every value paged before
    // the filter is written.
    CHECK(rig.applied.empty());
    REQUIRE(rig.held.size() == 4);
    CHECK(rig.rows.requests.back().search.empty());
    rig.held.back().resolve(listing({"a", "b", "c"}));
    rig.settle();
    REQUIRE(rig.applied.size() == 1);
    REQUIRE(rig.applied.back().columns.contains("name"));
    auto const& written = rig.applied.back().columns.at("name");
    REQUIRE(written.exclude.size() == 1);
    CHECK(written.exclude.front().oneOf == std::vector<std::string>{"b"});
    CHECK(written.include.empty());
}

// Mutations: take a capped count for the number of values (the plan excludes "a" of three where more are ticked); go
// on paging past an empty page.
TEST_CASE("filter menu: a count that is only a lower bound is paged to its end before a filter is written",
          "[ui][table][filter_menu]") {
    Rig rig;
    rig.open("name");
    rig.answer(0, atLeast({"a", "b"}));
    rig.menu.tick(0, false);
    rig.menu.apply();
    rig.settle();
    REQUIRE(rig.held.size() == 2);
    CHECK(rig.rows.requests.back().limit == 1);
    SECTION("the count fails") {
        rig.answer(1, failure("no count"));
        CHECK(rig.applied.empty());
        CHECK(rig.menu.note().contains("no count"));
    }
    SECTION("the count is known by now") {
        rig.answer(1, listing({"a"}));
        rig.answer(2, listing({"a", "b", "c"}));
        REQUIRE_FALSE(rig.applied.empty());
        CHECK(rig.applied.back().columns.contains("name"));
    }
    SECTION("the pages") {
        rig.answer(1, atLeast({"a"}));
        REQUIRE(rig.held.size() == 3);
        SECTION("one fails") {
            rig.answer(2, failure("no page"));
            CHECK(rig.applied.empty());
            CHECK(rig.menu.note().contains("no page"));
        }
        SECTION("the menu opens on another column meanwhile") {
            rig.open("other");
            rig.answer(2, atLeast({}));
            CHECK(rig.applied.empty());
            CHECK(rig.menu.state().target.column == "other");
        }
        SECTION("they end") {
            rig.answer(2, atLeast({"a", "b"}));
            REQUIRE(rig.held.size() == 4);
            CHECK(rig.rows.requests.back().offset == 2);
            rig.answer(3, atLeast({"c"}));
            rig.answer(4, atLeast({}));
            // The values are paged once more to name the ones that go.
            while (rig.applied.empty() && rig.held.size() > 5) {
                rig.answer(rig.held.size() - 1,
                           rig.rows.requests.back().offset == 0 ? atLeast({"a", "b", "c"}) : atLeast({}));
            }
            REQUIRE(rig.applied.size() == 1);
            auto const& written = rig.applied.back().columns.at("name");
            REQUIRE(written.exclude.size() == 1);
            CHECK(written.exclude.front().oneOf == std::vector<std::string>{"a"});
        }
    }
}

// Mutations: write a group's filter from pages that came after the menu moved on; take a failed page for no values.
TEST_CASE("filter menu: a group's ticks are named from its pages", "[ui][table][filter_menu]") {
    Rig rig;
    rig.openGroup({"a1", "a2"});
    rig.answer(0, listing({"x", "y", "z"}));
    rig.menu.tickAll(true);
    rig.menu.tick(1, false);
    rig.menu.apply();
    rig.settle();
    REQUIRE(rig.held.size() == 2);
    SECTION("a page fails") {
        rig.answer(1, failure("gone"));
        CHECK(rig.applied.empty());
        CHECK(rig.menu.note().contains("gone"));
    }
    SECTION("the menu closed") {
        rig.menu.close();
        rig.answer(1, listing({"x", "y", "z"}));
        CHECK(rig.applied.empty());
    }
    SECTION("they are written") {
        rig.answer(1, listing({"x", "y", "z"}));
        REQUIRE(rig.applied.size() == 1);
        REQUIRE(rig.applied.back().groups.size() == 1);
        REQUIRE(rig.applied.back().groups.front().include.size() == 1);
        CHECK(rig.applied.back().groups.front().include.front().oneOf == std::vector<std::string>{"x", "z"});
        // Opened again, it ticks what the filter keeps.
        rig.openGroup({"a1", "a2"});
        rig.answer(2, listing({"x", "y", "z"}));
        std::string ticked;
        for (ui::FilterListRow const& one : rig.menu.rows()) {
            ticked += one.checked ? one.label.substr(0, 1) : "";
        }
        CHECK(ticked == "xz");
    }
}

// Mutation: send a search for a number as it is typed in the locale.
TEST_CASE("filter menu: a number is searched as the rows hold it, a label by its value", "[ui][table][filter_menu]") {
    auto const sent = [](std::string const& locale, table::ColumnKind kind, std::string const& typed) {
        Rig rig;
        rig.host.format = [held = morph::ui::testing::formatFor(locale)]() -> morph::ui::FormatContext const& {
            return held;
        };
        rig.menu.setHost(rig.host);
        rig.open("n", kind, {table::ValueLabel{.operand = "7", .text = "Seven 1"}});
        rig.answer(0, listing({"1"}));
        rig.menu.search(typed);
        rig.settle();
        table::DistinctRequest const request = rig.rows.requests.back();
        return request.search + (request.also ? " also " + request.also->front() : std::string{});
    };
    for (table::ColumnKind const kind :
         {table::ColumnKind::Integer, table::ColumnKind::Decimal, table::ColumnKind::Quantity,
          table::ColumnKind::Measure, table::ColumnKind::Number}) {
        CAPTURE(static_cast<int>(kind));
        CHECK(sent("en", kind, "1,234.5") == "1234.5");
        CHECK(sent("de", kind, "1.234,5") == "1234.5");
        CHECK(sent("en", kind, "seven") == "seven also 7");
    }
    for (table::ColumnKind const kind : {table::ColumnKind::Text, table::ColumnKind::Key, table::ColumnKind::Bool}) {
        CAPTURE(static_cast<int>(kind));
        CHECK(sent("de", kind, "1.234,5") == "1.234,5");
    }
}

// Mutations: write what a filter the menu cannot show would become; leave its note out.
TEST_CASE("filter menu: a stored filter the menu cannot show stays as it is", "[ui][table][filter_menu]") {
    auto const day = [](std::string const& text) {
        table::FilterEntry entry;
        entry.oneOf = std::vector<std::string>{text};
        return entry;
    };
    Rig rig;
    table::ColumnFilter filter;
    table::ColumnKind kind = table::ColumnKind::Date;
    bool shown = false;
    SECTION("a day left out") { filter.exclude.push_back(day("2026-11-20")); }
    SECTION("an instant") {
        kind = table::ColumnKind::DateTime;
        filter.include.push_back(day("2026-11-20T10:00:00Z"));
    }
    SECTION("a day kept is shown as its range") {
        filter.include.push_back(day("2026-11-20"));
        shown = true;
    }
    rig.spec.columns.insert_or_assign("d", filter);
    rig.open("d", kind);
    REQUIRE(rig.menu.state().unshown != shown);
    CHECK(rig.menu.canApply());
    CHECK(rig.menu.note().empty() == shown);
    rig.menu.apply();
    rig.settle();
    CHECK_FALSE(rig.menu.state().open);
    CHECK(rig.applied.size() == (shown ? 1U : 0U));
    CHECK(rig.spec.columns.contains("d"));
}

// Mutation: commit a filter over the table's bounds.
TEST_CASE("filter menu: a filter over the table's bounds is refused with why", "[ui][table][filter_menu]") {
    Rig rig;
    std::optional<std::string> why = "too long";
    rig.host.overBounds = [&why](table::FilterSpec const&) { return why; };
    rig.menu.setHost(rig.host);
    rig.open("name");
    rig.answer(0, listing({"a", "b"}));
    rig.menu.tick(0, false);
    rig.menu.apply();
    rig.settle();
    CHECK(rig.applied.empty());
    CHECK(rig.menu.note().contains("too long"));
    why.reset();
    rig.menu.apply();
    rig.settle();
    CHECK(rig.applied.size() == 1);
    CHECK_FALSE(rig.menu.state().open);
}

// Mutation: read a time by its digits alone, wherever they stand.
TEST_CASE("filter menu: a range's end is a day or an instant in UTC, nothing else", "[ui][table][filter_menu]") {
    using morph::ui::detail::filtermenu::rangeOf;
    auto const range = rangeOf("2026-11-20T10:30:05Z..2026-11-20T10:30:06Z");
    REQUIRE(range.has_value());
    CHECK(range->second - range->first == 1);
    CHECK(rangeOf("2026-11-20T00:00:00Z..2026-11-20").has_value());
    for (std::string_view const end : {"2026-11-20T10:30:05", "2026-11-20T10:30:05X", "2026-11-20Tx0:30:05Z",
                                       "2026-11-20T10:x0:05Z", "2026-11-20T10:30:x5Z", "2026-11-20T10:30:05.5Z", ""}) {
        CAPTURE(end);
        CHECK_FALSE(rangeOf(std::string{end} + "..2026-11-21").has_value());
        CHECK_FALSE(rangeOf("2026-11-19.." + std::string{end}).has_value());
    }
}
