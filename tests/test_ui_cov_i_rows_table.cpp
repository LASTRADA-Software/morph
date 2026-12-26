// SPDX-License-Identifier: Apache-2.0

// A table over `rows` and the properties that shape its arrangement: where its state is kept, how long its sort may
// be, its column groups, a bound layout, and what a copy and a cell's menu do at their edges.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <memory>
#include <morph/table/state_store.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui_table_support.hpp"

namespace {

using namespace std::chrono_literals;
using morph::ui::Key;
using morph::ui::MenuEntry;
using morph::ui::testing::chooseMenu;
using morph::ui::testing::clipboardText;
using morph::ui::testing::elementValue;
using morph::ui::testing::entryOf;
using morph::ui::testing::GatedTableStateStore;
using morph::ui::testing::kThree;
using morph::ui::testing::labelsOf;
using morph::ui::testing::pressCopy;
using morph::ui::testing::rowKeys;
using morph::ui::testing::rowsDoc;
using morph::ui::testing::statusOf;
using morph::ui::testing::storeExecutor;
using morph::ui::testing::TableHarness;
using morph::ui::testing::tableOf;

}  // namespace

TEST_CASE("covi rows table: persist says whether and under what name the arrangement is kept",
          "[covi][ui][table][state]") {
    struct Case {
        char const* what;
        std::string extra;
        bool kept;
        std::string qualifier;
    };
    for (Case const& item : std::vector<Case>{
             {.what = "by default, under the screen's id", .extra = "", .kept = true, .qualifier = "samples"},
             {.what = "persist true", .extra = R"(,"persist":true)", .kept = true, .qualifier = "samples"},
             {.what = "persist false", .extra = R"(,"persist":false)", .kept = false, .qualifier = ""},
             {.what = "persist under a name", .extra = R"(,"persist":"mine")", .kept = true, .qualifier = "mine"},
         }) {
        INFO(item.what);
        auto const store = std::make_shared<GatedTableStateStore>(storeExecutor(), R"({"version":1})");
        TableHarness h{store};
        auto const screen = h.mount(rowsDoc(kThree, item.extra));
        store->release();
        h.settle();
        h.backend.clickHeader(tableOf(h), 1);
        h.advance(500ms);
        if (item.kept) {
            CHECK(store->loads() >= 1);
            CHECK(store->lastLoadKey().qualifier == item.qualifier);
            CHECK(store->saves() == 1);
        } else {
            CHECK(store->loads() == 0);
            CHECK(store->saves() == 0);
        }
        CHECK(elementValue(*screen, "list", "sort") == R"([{"column":"name","direction":"asc"}])");
    }
}

TEST_CASE("covi rows table: a sort chain holds as many keys as maxSortKeys says", "[covi][ui][table]") {
    TableHarness h;
    auto const screen = h.mount(rowsDoc(kThree, R"(,"maxSortKeys":1)"));
    int const table = tableOf(h);
    h.backend.clickHeader(table, 0);
    h.settle();
    REQUIRE(elementValue(*screen, "list", "sort") == R"([{"column":"id","direction":"asc"}])");
    h.backend.clickHeader(table, 1, morph::ui::HeaderClick::Shift);
    h.settle();
    CHECK(elementValue(*screen, "list", "sort") == R"([{"column":"id","direction":"asc"}])");
    CHECK_FALSE(statusOf(h).message.empty());
}

TEST_CASE("covi rows table: a group's label and members reach the header row", "[covi][ui][table]") {
    SECTION("a labelled group") {
        TableHarness h;
        auto const screen =
            h.mount(rowsDoc(kThree, R"(,"groups":[{"id":"g","label":"Both","columns":{"lit":["id","name"]}}])"));
        CHECK(h.backend.prop(tableOf(h), "columnGroups") == "[Both:0+2]");
    }
    SECTION("a group with no label is named by its id") {
        TableHarness h;
        auto const screen = h.mount(rowsDoc(kThree, R"(,"groups":[{"id":"g","columns":{"lit":["name","weight"]}}])"));
        CHECK(h.backend.prop(tableOf(h), "columnGroups") == "[g:1+2]");
    }
}

TEST_CASE("covi rows table: a bound layout is the document's alone, a null literal leaves the table its own",
          "[covi][ui][table]") {
    constexpr std::string_view kBound = R"(,"layout":{"lit":{"order":["name","id","weight"],"hidden":[],"pinned":0,)"
                                        R"("widths":{}}})";
    SECTION("bound") {
        TableHarness h;
        auto const screen = h.mount(rowsDoc(kThree, kBound));
        REQUIRE(elementValue(*screen, "list", "visibleColumns") == R"(["name","id","weight"])");
        chooseMenu(h, tableOf(h), 0, {"Hide column"});
        h.settle();
        CHECK(elementValue(*screen, "list", "visibleColumns") == R"(["name","id","weight"])");
    }
    SECTION("a null literal binds nothing") {
        TableHarness h;
        auto const screen = h.mount(rowsDoc(kThree, R"(,"layout":{"lit":null})"));
        REQUIRE(elementValue(*screen, "list", "visibleColumns") == R"(["id","name","weight"])");
        chooseMenu(h, tableOf(h), 0, {"Hide column"});
        h.settle();
        CHECK(elementValue(*screen, "list", "visibleColumns") == R"(["name","weight"])");
    }
}

TEST_CASE("covi rows table: a copy with the focus on a column that is hidden copies nothing", "[covi][ui][table]") {
    TableHarness h;
    auto const screen = h.mount(rowsDoc(kThree));
    int const table = tableOf(h);
    h.backend.focusMove(table, morph::ui::FocusMove::First);
    h.settle();
    pressCopy(h, table);
    REQUIRE_FALSE(clipboardText(h).empty());
    std::string const shown = clipboardText(h);
    chooseMenu(h, table, 0, {"Hide column"});
    h.settle();
    REQUIRE(elementValue(*screen, "list", "visibleColumns") == R"(["name","weight"])");
    pressCopy(h, table);
    CHECK(clipboardText(h) == shown);
}

TEST_CASE("covi rows table: a cell's menu names no filter for a column the table lacks, and filters by a value",
          "[covi][ui][table][menu]") {
    TableHarness h;
    auto const screen = h.mount(rowsDoc(kThree));
    int const table = tableOf(h);
    std::vector<MenuEntry> const past = h.backend.rightClickCell(table, Key{std::string{"b"}}, 99);
    CHECK(labelsOf(past) ==
          std::vector<std::string>{"Copy", "Copy with headers", "Filter by this value", "Exclude this value"});
    CHECK_FALSE(entryOf(past, "Filter by this value").enabled);
    CHECK(entryOf(h.backend.rightClickCell(table, Key{std::string{"b"}}, 1), "Filter by this value").enabled);
    h.backend.chooseCellMenu(table, Key{std::string{"b"}}, 1, {"Filter by this value"});
    h.settle();
    CHECK(rowKeys(h, table) == std::vector<std::string>{"b"});
    h.backend.chooseCellMenu(table, Key{std::string{"b"}}, 1, {"Exclude this value"});
    h.settle();
    CHECK(rowKeys(h, table).empty());
}

// Mutation: the rows mount giving no `onSelectRange` (the Shift-click over the source then selects nothing).
TEST_CASE("covi rows table: a click, a range and select all select rows by their keys", "[covi][ui][table]") {
    TableHarness h;
    auto const screen = h.mount(rowsDoc(kThree, R"(,"selectionMode":"multiple")"));
    int const table = tableOf(h);
    h.backend.clickRow(table, Key{std::string{"a"}});
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == R"(["a"])");
    h.backend.clickRow(table, Key{std::string{"c"}}, morph::ui::RowClick::Range);
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == R"(["a","b","c"])");
    h.backend.ctrlClickRow(table, Key{std::string{"b"}});
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == R"(["a","c"])");
    h.backend.clickRow(table, Key{std::string{"b"}});
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == R"(["b"])");
    h.backend.selectAll(table);
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == R"(["a","b","c"])");
}

// Mutation: an `Extend` keeping only the rows the filter shows -> a and c are lost.
TEST_CASE("covi rows table: a Ctrl-click keeps the selected rows the filter hides, a plain click does not",
          "[covi][ui][table]") {
    TableHarness h;
    auto const screen = h.mount(rowsDoc(kThree, R"(,"selectionMode":"multiple")"));
    int const table = tableOf(h);
    h.backend.clickRow(table, Key{std::string{"a"}});
    h.backend.ctrlClickRow(table, Key{std::string{"c"}});
    h.settle();
    h.backend.chooseCellMenu(table, Key{std::string{"b"}}, 1, {"Filter by this value"});
    h.settle();
    REQUIRE(rowKeys(h, table) == std::vector<std::string>{"b"});
    REQUIRE(elementValue(*screen, "list", "selection") == R"(["a","c"])");
    h.backend.ctrlClickRow(table, Key{std::string{"b"}});
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == R"(["a","c","b"])");
    h.backend.clickRow(table, Key{std::string{"b"}});
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == R"(["b"])");
}

namespace {

// Forty rows `k00` to `k39`, the first twenty in group `x` and the rest in `y`.
std::string fortyGroupedRows() {
    std::string out = "[";
    for (int at = 0; at < 40; ++at) {
        std::string const id = (at < 10 ? "k0" : "k") + std::to_string(at);
        out += at == 0 ? "" : ",";
        out += R"({"id":")";
        out += id;
        out += R"(","name":")";
        out += id;
        out += R"(","g":")";
        out += at < 20 ? "x" : "y";
        out += R"("})";
    }
    return out + "]";
}

// The selection's JSON text of the keys `k<first>` to `k<last>`.
std::string keysFrom(int first, int last) {
    std::string out = "[";
    for (int at = first; at <= last; ++at) {
        out += std::string{at == first ? "" : ","} + (at < 10 ? R"("k0)" : R"("k)") + std::to_string(at) + R"(")";
    }
    return out + "]";
}

// The ranges of the case below, on a table that holds every row or on a windowed one (threshold 5, no overscan).
void rangeOverGroups(bool windowed) {
    std::string extra = R"(,"selectionMode":"multiple","group":{"by":{"row":"g"},"heading":{"kind":"text",)"
                        R"("text":{"row":"key"}},"summaries":[{"key":"n"}]})";
    if (windowed) {
        extra += R"(,"virtualizeThreshold":5,"virtualizeOverscan":0)";
    }
    TableHarness h;
    auto const screen = h.mount(rowsDoc(fortyGroupedRows(), extra));
    int const table = tableOf(h);
    h.backend.scrollTable(table, 0, 5);
    h.settle();
    h.backend.clickRow(table, Key{std::string{"k00"}});
    h.settle();
    REQUIRE(elementValue(*screen, "list", "selection") == R"(["k00"])");
    h.backend.scrollTable(table, 36, 5);
    h.settle();
    if (windowed) {
        REQUIRE_FALSE(std::ranges::contains(rowKeys(h, table), std::string{"k00"}));
    }
    // From k00 (view row 1) to k35 (view row 38), over x's summary and y's heading.
    h.backend.clickRow(table, Key{std::string{"k35"}}, morph::ui::RowClick::Range);
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == keysFrom(0, 35));
    // A range from a heading to a summary selects the keyed rows between them.
    h.backend.selectTableRange(table, 22, 43);
    h.settle();
    CHECK(elementValue(*screen, "list", "selection") == keysFrom(20, 39));
    // An added range keeps the selection, and adds only the keys it lacks.
    h.backend.selectTableRange(table, 0, 3, morph::ui::SelectionChange::Extend);
    h.settle();
    std::string expected = keysFrom(20, 39);
    expected.pop_back();
    expected += "," + keysFrom(0, 2).substr(1);
    CHECK(elementValue(*screen, "list", "selection") == expected);
}

}  // namespace

// The view rows: x's heading (0), k00 to k19 (1-20), x's summary (21), y's heading (22), k20 to k39 (23-42) and y's
// summary (43). Mutations: the rows mount giving no `onSelectRange` (the range selects nothing); resolving a range
// over the realized rows alone (the windowed range loses k00); keeping a summary's key in a range (the selection
// names it); applying an `Extend` range as `Replace` (k20 to k39 drop).
TEST_CASE("covi rows table: a range over the source passes over headings and summaries, realized or not",
          "[covi][ui][table]") {
    for (bool const windowed : {false, true}) {
        INFO((windowed ? "windowed" : "every row realized"));
        rangeOverGroups(windowed);
    }
}

TEST_CASE("covi rows table: a bound sort with entries that name no column or direction still marks the keys it can",
          "[covi][ui][table]") {
    TableHarness h;
    std::string doc = rowsDoc(kThree, R"(,"sort":{"ref":"s"})");
    doc.insert(doc.find(R"("state":{)") + 9, R"("s":{"init":{"lit":[{"column":"name"},{"column":5,"direction":"asc"},)"
                                             R"({"column":"id","direction":7}]}},)");
    auto const screen = h.mount(doc);
    int const table = tableOf(h);
    std::vector<std::string> const labels = labelsOf(morph::ui::testing::menuOf(h, table, 1));
    CHECK(std::ranges::contains(labels, std::string{"Remove from sort"}));
    CHECK_FALSE(morph::ui::testing::reportsOf(h).empty());
}

TEST_CASE("covi rows table: a table in a template over names its own rows and keeps no state", "[covi][ui][table]") {
    auto const store = std::make_shared<GatedTableStateStore>(storeExecutor(), R"({"version":1})");
    TableHarness h{store};
    auto const screen = h.mount(
        R"({"vocab":"ui/1","id":"fe","view":{"kind":"forEach","rows":{"lit":[{"name":"one","rows":)"
        R"([{"id":"a","v":2},{"id":"b","v":1}]}]},"key":{"row":"name"},"children":[{"kind":"table","id":"t",)"
        R"("testId":"t","rows":{"row":"rows"},"key":{"row":"id"},"columns":[{"id":"id","label":"Id","sortable":true},)"
        R"({"id":"v","label":"V","sortable":true}]}]}})");
    int const table = h.byTestId("Table", "t");
    h.backend.clickHeader(table, 1);
    h.advance(500ms);
    CHECK(rowKeys(h, table) == std::vector<std::string>{"b", "a"});
    CHECK(store->saves() == 0);
}

// The heading of the only group reads its first row, which the filter hides: the engine's view shows the second row
// alone, and an edit of the first is no change of it. Mutation: headings told as a change of their run's first row
// alone (the heading stays at 5).
TEST_CASE("covi rows table: a heading follows a row the filter hides", "[covi][ui][interpreter][table]") {
    TableHarness h;
    auto const screen = h.mount(R"({"vocab":"ui/1","id":"headings",
      "state":{"items":{"init":{"lit":[{"id":1,"g":"A","name":"a","qty":5},{"id":2,"g":"A","name":"b","qty":7}]}}},
      "view":{"kind":"column","children":[
        {"kind":"button","testId":"set","label":"Set","onClick":[{"set":"items","value":{"lit":[
          {"id":1,"g":"A","name":"a","qty":6},{"id":2,"g":"A","name":"b","qty":7}]}}]},
        {"kind":"table","testId":"t","rows":{"ref":"items"},"key":{"row":"id"},
         "group":{"by":{"row":"g"},"heading":{"kind":"text","testId":"head","text":{"fn":"format","args":["{0}",
           {"row":"first.qty"}]}}},
         "columns":[{"id":"name","label":"Name","filterable":true},{"id":"qty","label":"Qty"}]}]}})");
    h.settle();
    int const table = h.byTestId("Table", "t");
    REQUIRE(rowKeys(h, table).size() == 3);  // the heading and both rows
    h.backend.chooseCellMenu(table, Key{std::int64_t{2}}, 0, {"Filter by this value"});
    h.settle();
    REQUIRE(rowKeys(h, table).size() == 2);  // the heading and row 2
    REQUIRE(h.text("head") == "5");
    h.backend.click(h.byTestId("Button", "set"));
    h.settle();
    CHECK(h.text("head") == "6");
}

// Mutation: read the rows untracked where the regrouping depends on them (with no row at the mount, `by` is never
// read, so nothing follows the state it names).
TEST_CASE("covi rows table: a state `by` reads regroups rows that came after the table was made",
          "[covi][ui][table]") {
    TableHarness h;
    auto const screen = h.mount(R"({"vocab":"ui/1","id":"late",
      "state":{"items":{"init":{"lit":[]}},"byName":{"init":false}},
      "view":{"kind":"column","children":[
        {"kind":"button","testId":"load","label":"Load","onClick":[{"set":"items","value":{"lit":[
          {"id":1,"g":"A","name":"a"},{"id":2,"g":"A","name":"b"}]}}]},
        {"kind":"button","testId":"flip","label":"Flip","onClick":[{"set":"byName","value":true}]},
        {"kind":"table","testId":"t","rows":{"ref":"items"},"key":{"row":"id"},
         "group":{"by":{"if":[{"ref":"byName"},{"row":"name"},{"row":"g"}]},
                  "heading":{"kind":"text","text":{"row":"key"}}},
         "columns":[{"id":"name","label":"Name"}]}]}})");
    h.settle();
    int const table = h.byTestId("Table", "t");
    h.backend.click(h.byTestId("Button", "load"));
    h.settle();
    REQUIRE(rowKeys(h, table).size() == 3);  // one heading and two rows
    h.backend.click(h.byTestId("Button", "flip"));
    h.settle();
    CHECK(rowKeys(h, table).size() == 4);  // a heading for each name
}
