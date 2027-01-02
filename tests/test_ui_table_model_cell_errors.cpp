// SPDX-License-Identifier: Apache-2.0

// A reply's field errors on a model-backed table's cells, and focus after an edit.
//
// Part of the client table model tests; see docs/spec/table/table.md.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <morph/core/registry.hpp>
#include <morph/forms/forms.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/table/data_source.hpp>
#include <morph/table/description.hpp>
#include <morph/table/edits.hpp>
#include <morph/table/query.hpp>
#include <morph/table/sort.hpp>
#include <morph/table/view_change.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/table_rows.hpp>
#include <morph/ui/value.hpp>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ui_table_model_support.hpp"
#include "ui_table_support.hpp"

namespace table = morph::table;

using namespace table_model_support;

using morph::ui::testing::describeJson;
using namespace std::chrono_literals;
using morph::ui::testing::change;
using morph::ui::testing::TableHarness;

// Mutation: editErrorsOf reading no `errors` member (the refused cell shows no error).

TEST_CASE("model table: a reply's field errors land on the cells they name", "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"editMode":"row")"));
    typeCell(h, 0, "label", "a");
    typeCell(h, 0, "remark", "b");
    h.backend.clickCell(h.byTestId("Table", "t"), 1, columnIndex(h, "label"));  // focus leaves row 1
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenRow") == 1);
    h.reply(h.dispatcher.last("Lims_EditSpecimenRow"), R"({"errors":{"values.remarkText":["too long"]}})");
    CHECK(cellMarks(h, 1, "remark").contains('e'));
    CHECK(!cellMarks(h, 1, "label").contains('e'));
}

// Mutation: sendRowEdit ignoring the reply's failed rows (the cell is marked modified instead).

TEST_CASE("model table: a failed row refuses its cells", "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc());
    int const table = h.byTestId("Table", "t");
    h.backend.clickCell(table, 0, columnIndex(h, "count"));
    h.settle();
    h.backend.typeInto(table, "4");
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"),
            R"({"rows":{"rows":[],"failed":[{"key":1,"message":"Locked by Ann"}]}})");
    CHECK(cellMarks(h, 1, "count") == "e");
}

// A refused cell says why while it has focus, in the status line and as its tooltip, whether the server refused it
// or its value did not encode. Mutation: the status taking only the table's own message, and the cell's accent
// leaving the edit's error out (both empty).
TEST_CASE("model table: a refused cell says why in the status line and its tooltip while it has focus",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"enterMoves":"none")"));
    int const table = h.byTestId("Table", "t");
    h.backend.clickCell(table, 0, columnIndex(h, "count"));
    h.settle();
    h.backend.typeInto(table, "4");
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"),
            R"({"rows":{"rows":[],"failed":[{"key":1,"message":"Locked by Ann"}]}})");
    REQUIRE(cellMarks(h, 1, "count") == "e");
    h.backend.clickCell(table, 1, columnIndex(h, "label"));
    h.settle();
    CHECK(statusOf(h, table).message.empty());
    h.backend.clickCell(table, 0, columnIndex(h, "count"));
    h.settle();
    CHECK(statusOf(h, table).message.contains("Locked by Ann"));
    CHECK(cellAccent(h, 1, "count").tooltip.contains("Locked by Ann"));
    CHECK(cellAccent(h, 1, "label").tooltip.empty());
}

// Mutation: a success whose rows do not name the row waiting for a fetch (the cell stays modified).

TEST_CASE("model table: an edit that changes no row leaves nothing waiting", "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc());
    int const table = h.byTestId("Table", "t");
    h.backend.clickCell(table, 0, columnIndex(h, "count"));
    h.settle();
    h.backend.typeInto(table, "1");  // the value it holds
    h.settle();
    h.backend.typeInto(table, "4");
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"), R"({"rows":{"rows":[]}})");
    CHECK(cellMarks(h, 1, "count").empty());  // with no page since
}

// Mutation: an unnamed refusal of one call landing on every cell of the request (the label, saved by its own call,
// shows the count's error).

TEST_CASE("model table: a refusal of one call of a row lands on that call's cells", "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"editMode":"row")"));
    typeCell(h, 0, "count", "4");
    typeCell(h, 0, "label", "a");
    h.backend.clickCell(h.byTestId("Table", "t"), 1, columnIndex(h, "label"));
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 1);
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenRow") == 1);
    h.fail(h.dispatcher.last("Lims_EditSpecimenCount"));
    h.reply(h.dispatcher.last("Lims_EditSpecimenRow"), R"({"rows":{"rows":[{"key":1}]}})");
    CHECK(cellMarks(h, 1, "count").contains('e'));
    CHECK(!cellMarks(h, 1, "label").contains('e'));
}

namespace {

// Answers every open `Table.samples` call with row @p key at view row 0, as a keyed reply holding the columns each
// call names.

void answerKeyed(TableHarness& h, std::int64_t key) {
    for (int round = 0; round < 8 && morph::ui::testing::openCalls(h, "Table.samples") > 0; ++round) {
        std::size_t const call = morph::ui::testing::oldestOpen(h, "Table.samples");
        table::GenericPage page;
        page.revision = editDescription().revision;
        page.columns = morph::ui::testing::queryOf(h, call).columns.value_or(std::vector<std::string>{});
        page.total = 3;
        page.totalKind = table::TotalKind::Exact;
        page.keys.emplace_back(key);
        page.indices.push_back(0);
        CompanionRow const row = editRow(key);
        table::GenericRow cells;
        for (std::string const& column : page.columns) {
            auto const found = row.find(column);
            cells.push_back(found == row.end() ? table::Cell{} : found->second);
        }
        page.rows.push_back(std::move(cells));
        h.reply(call, glz::write_json(page).value_or(""));
    }
}

}  // namespace

// Mutation: node() binding the cell selection for every source (the editable model table's backend is given one).

TEST_CASE("model table: an editable model table keeps its row selection in the mount",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"selectionMode":"multiple")"));
    int const table = h.byTestId("Table", "t");
    CHECK_FALSE(h.backend.hasProp(table, "cellSelection"));
    CHECK(!h.backend.prop(table, "keys").contains("Shift+Down"));
    CHECK(!h.backend.prop(table, "keys").contains("Ctrl+A"));
}

// Mutation: ModelGridSource::moveKey not telling the controller (focus stays on key 1, which the view no longer has:
// typing is refused as not loaded and nothing is sent).

TEST_CASE("model table: focus follows a key an edit changed, in the mount", "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"enterMoves":"none")"));
    int const table = h.byTestId("Table", "t");
    std::size_t const count = columnIndex(h, "count");
    h.backend.clickCell(table, 0, count);
    h.settle();
    h.backend.typeInto(table, "4");
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"), R"({"rows":{"rows":[{"key":9,"from":1}]}})");
    change(h, {1, 9});
    answerKeyed(h, 9);  // row 9 now where row 1 was
    CHECK(h.backend.focusCell(table) == std::pair{std::size_t{0}, count});
    h.backend.typeInto(table, "5");
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 2);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_EditSpecimenCount")).body == R"({"key":9,"value":5})");
}

namespace {

// Answers the open `Table.samples` calls of the edit table that @p keyed selects (keyed fetches, or page fetches),
// each with the columns it names: a page's rows keyed `keyAt(viewRow)`, a keyed fetch's the rows @p found gives as
// key and view row.

void answerEdits(TableHarness& h, bool keyed, std::function<std::int64_t(std::int64_t)> const& keyAt,
                 std::vector<std::pair<std::int64_t, std::int64_t>> const& found, std::int64_t total) {
    for (int round = 0; round < 32; ++round) {
        std::optional<std::size_t> call;
        for (std::size_t index = 0; index < h.dispatcher.calls.size(); ++index) {
            auto const& made = h.dispatcher.calls[index];
            if (made.action == "Table.samples" && !made.answered && !made.options.stop.stop_requested() &&
                morph::ui::testing::queryOf(h, index).keys.has_value() == keyed) {
                call = index;
                break;
            }
        }
        if (!call) {
            return;
        }
        table::TableQuery const query = morph::ui::testing::queryOf(h, *call);
        table::GenericPage page;
        page.revision = editDescription().revision;
        page.columns = query.columns.value_or(std::vector<std::string>{});
        page.total = total;
        page.totalKind = table::TotalKind::Exact;
        std::vector<std::pair<std::int64_t, std::int64_t>> rows = found;
        if (!keyed) {
            page.offset = query.page.offset;
            rows.clear();
            for (std::int64_t at = query.page.offset; at < std::min(total, query.page.offset + query.page.limit);
                 ++at) {
                rows.emplace_back(keyAt(at), at);
            }
        }
        for (auto const& [key, viewRow] : rows) {
            page.keys.emplace_back(key);
            if (keyed) {
                page.indices.push_back(viewRow);
            }
            CompanionRow const row = editRow(key);
            table::GenericRow cells;
            for (std::string const& column : page.columns) {
                auto const cell = row.find(column);
                cells.push_back(cell == row.end() ? table::Cell{} : cell->second);
            }
            page.rows.push_back(std::move(cells));
        }
        h.reply(*call, glz::write_json(page).value_or(""));
    }
}

// Mounts the edit table over 9,093 rows keyed by view row + 1, thirty in view, and focuses (8, count) at view row 7.

int mountLargeAndFocus(TableHarness& h, std::unique_ptr<morph::ui::Screen>& screen) {
    screen = h.mount(editDoc());
    morph::ui::testing::replyDescribe(h, describeJson(editDescription()));
    int const table = h.byTestId("Table", "t");
    h.backend.scrollTable(table, 0, 30);
    h.settle();
    answerEdits(h, false, [](std::int64_t at) { return at + 1; }, {}, 9'093);
    h.backend.clickCell(table, 7, morph::ui::testing::columnIndex(h, "count"));
    h.settle();
    REQUIRE(h.backend.focusCell(table).first == 7);
    return table;
}

}  // namespace

// Mutation: the mount's focusLocated ignoring the located index (focus stays at view row 7, which another key now
// holds, and typing edits nothing there).

TEST_CASE("model table: a focused row a new order moves off the window is located, in the mount",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    std::unique_ptr<morph::ui::Screen> screen;
    int const table = mountLargeAndFocus(h, screen);
    h.backend.clickHeader(table, 1);  // a new order: the window resets
    h.settle();
    auto const reordered = [](std::int64_t at) -> std::int64_t {
        if (at == 7) {
            return 10'000;
        }
        return at == 5'000 ? 8 : at + 1;
    };
    answerEdits(h, false, reordered, {}, 9'093);
    answerEdits(h, true, reordered, {{8, 5'000}}, 9'093);  // the mount's locate: row 8 is at 5,000
    CHECK(h.backend.focusCell(table).first == 5'000);
    h.advance(80ms);  // the window's settle after a scroll
    answerEdits(h, false, reordered, {}, 9'093);
    CHECK(h.backend.focusCell(table).first == 5'000);
    h.backend.typeInto(table, "3");
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 1);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_EditSpecimenCount")).body == R"({"key":8,"value":3})");
}

// Mutation: the mount's reportFocus not handing a grid the row that took focus (the grid keeps the gone key: typing
// posts "This value is not loaded yet" and nothing is sent).

TEST_CASE("model table: when the focused row leaves the view, focus moves to the row now at its place",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    std::unique_ptr<morph::ui::Screen> screen;
    int const table = mountLargeAndFocus(h, screen);
    h.backend.clickHeader(table, 1);
    h.settle();
    auto const without = [](std::int64_t at) { return at == 7 ? std::int64_t{10'000} : at + 1; };  // row 8 is gone
    answerEdits(h, false, without, {}, 9'093);
    answerEdits(h, true, without, {}, 9'093);  // the locate: the view lacks row 8
    CHECK(h.backend.focusCell(table).first == 7);
    h.backend.typeInto(table, "3");
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 1);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_EditSpecimenCount")).body == R"({"key":10000,"value":3})");
}

// A row commit of two calls, crossed with the shape of one call's field errors: one naming no cell of its call, one
// naming its own cell, and a `CellEdit` call's `value`. Each lands on that call's cells, never on the cell the other
// call saved.
// Mutation: merge the calls' field errors before matching them -> the row call's `key` error marks `count` too.
TEST_CASE("model table: a field error of one call of a row commit lands on that call's cells",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    struct Case {
        std::string_view name;
        std::string_view refusing;
        std::string_view errors;
        std::string_view marked;
        std::string_view clean;
    };
    for (Case const& item : std::vector<Case>{
             {.name = "the row call names no cell",
              .refusing = "Lims_EditSpecimenRow",
              .errors = R"({"errors":{"key":["Locked by Ann"]}})",
              .marked = "label",
              .clean = "count"},
             {.name = "the row call names its own cell",
              .refusing = "Lims_EditSpecimenRow",
              .errors = R"({"errors":{"label":["Too long"]}})",
              .marked = "label",
              .clean = "count"},
             {.name = "the cell call names its value",
              .refusing = "Lims_EditSpecimenCount",
              .errors = R"({"errors":{"value":["Too big"]}})",
              .marked = "count",
              .clean = "label"},
         }) {
        INFO(item.name);
        TableHarness h;
        addEditActions(h);
        auto const screen = mountEdits(h, editDoc(R"(,"editMode":"row")"));
        typeCell(h, 0, "count", "4");
        typeCell(h, 0, "label", "a");
        h.backend.clickCell(h.byTestId("Table", "t"), 1, columnIndex(h, "label"));
        h.settle();
        REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 1);
        REQUIRE(h.dispatcher.count("Lims_EditSpecimenRow") == 1);
        for (std::string_view const action : {"Lims_EditSpecimenCount", "Lims_EditSpecimenRow"}) {
            h.reply(h.dispatcher.last(std::string{action}), action == item.refusing
                                                                ? std::string{item.errors}
                                                                : std::string{R"({"rows":{"rows":[{"key":1}]}})"});
        }
        INFO("marked '" << cellMarks(h, 1, item.marked) << "' clean '" << cellMarks(h, 1, item.clean) << "'");
        CHECK(cellMarks(h, 1, item.marked).contains('e'));
        CHECK(!cellMarks(h, 1, item.clean).contains('e'));
    }
}

// A row commit of two `CellEdit` calls, whose cells both carry the member name `value`, crossed with which call is
// refused: the refusal marks that call's cell and never the other's.
// Mutation: match an error to the first cell whose member name it gives (the second call's `value` marks `count`).
TEST_CASE("model table: a value error of one of two CellEdit calls of a row commit lands on that call's cell",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    for (std::string_view const refused : {"count", "count2"}) {
        CAPTURE(refused);
        TableHarness h;
        addEditActions(h);
        table::TableDescription d = editDescription();
        d.columns.push_back(table::TableColumn{.info = {.id = "count2", .kind = table::ColumnKind::Integer},
                                               .label = "Count 2",
                                               .edit = table::EditInfo{.action = "Lims_EditSpecimenCount"}});
        table::TableDescription const described = table::describe(std::move(d));
        auto const screen =
            h.mount(doc(R"({"kind":"table","id":"t","testId":"t","model":"sample","table":"samples",)"
                        R"("editMode":"row","columns":[{"id":"id"},{"id":"count"},{"id":"count2"}]})"));
        replyDescribe(h, describeJson(described));
        table::GenericPage page;
        page.revision = described.revision;
        page.columns = lastQuery(h).columns.value_or(std::vector<std::string>{});
        page.total = 3;
        page.totalKind = table::TotalKind::Exact;
        for (std::int64_t key = 1; key <= 3; ++key) {
            CompanionRow row = editRow(key);
            row.insert_or_assign("count2", table::Cell{key});
            page.keys.emplace_back(key);
            table::GenericRow cells;
            for (std::string const& column : page.columns) {
                auto const found = row.find(column);
                cells.push_back(found == row.end() ? table::Cell{} : found->second);
            }
            page.rows.push_back(std::move(cells));
        }
        replyPage(h, glz::write_json(page).value_or(""));
        typeCell(h, 0, "count", "4");
        typeCell(h, 0, "count2", "5");
        h.backend.clickCell(h.byTestId("Table", "t"), 1, columnIndex(h, "count"));
        h.settle();
        REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 2);
        std::string const refusedBody = refused == "count" ? R"({"key":1,"value":4})" : R"({"key":1,"value":5})";
        std::string bodies;
        std::vector<std::pair<std::size_t, bool>> edits;  // each edit call, and whether it is the refused one
        for (std::size_t at = 0; at < h.dispatcher.calls.size(); ++at) {
            auto const& call = h.dispatcher.calls[at];
            if (call.action == "Lims_EditSpecimenCount") {
                bodies += call.body + " ";
                edits.emplace_back(at, call.body == refusedBody);
            }
        }
        INFO("bodies " << bodies);
        REQUIRE(std::ranges::count(edits, true, &std::pair<std::size_t, bool>::second) == 1);
        for (auto const& [at, refusing] : edits) {
            h.reply(at, refusing ? std::string{R"({"errors":{"value":["too big"]}})"}
                                 : std::string{R"({"rows":{"rows":[{"key":1}]}})"});
        }
        std::string_view const saved = refused == "count" ? "count2" : "count";
        INFO("refused marks '" << cellMarks(h, 1, refused) << "' saved marks '" << cellMarks(h, 1, saved) << "'");
        CHECK(cellMarks(h, 1, refused).contains('e'));
        CHECK(!cellMarks(h, 1, saved).contains('e'));
    }
}

// Mutation: a new description's grid starting with no held cells (the row leaves, and neither cell is sent).

TEST_CASE("model table: a new description keeps the row's edits and the open editor's text",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"editMode":"row")"));
    typeCell(h, 0, "label", "a");
    int const table = h.byTestId("Table", "t");
    h.backend.clickCell(table, 0, columnIndex(h, "remark"));
    h.settle();
    h.backend.typeInto(table, "b");  // the editor stays open
    h.settle();
    table::TableDescription next = editDescription();
    next.label = "Samples, renamed";
    next.columns.at(1).label = "Sample name";
    next = table::describe(std::move(next));
    std::string const before = table::describe(editDescription()).revision;
    auto const renamed = [&before, &next](std::string page) {
        REQUIRE(page.contains(before));
        return page.replace(page.find(before), before.size(), next.revision);
    };
    change(h, {2});
    replyPage(h, renamed(editPage(h, {editRow(2), editRow(1)}, {1, 0})));  // row 1 is asked for with it
    replyDescribe(h, describeJson(next));
    replyPage(h, renamed(editPage(h, {editRow(1), editRow(2), editRow(3)})));
    REQUIRE(std::ranges::contains(headerLabels(h, "t"), std::string{"Sample name"}));  // mounted again
    CHECK(h.dispatcher.count("Lims_EditSpecimenRow") == 0);
    h.backend.clickCell(h.byTestId("Table", "t"), 1, columnIndex(h, "label"));
    h.settle();
    h.backend.clickCell(h.byTestId("Table", "t"), 0, columnIndex(h, "label"));
    h.settle();
    h.backend.clickCell(h.byTestId("Table", "t"), 1, columnIndex(h, "label"));
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenRow") == 1);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_EditSpecimenRow")).body.contains(R"("label":"a")"));
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_EditSpecimenRow")).body.contains(R"("remarkText":"b")"));
}

// Mutation: a call's failed row compared only with the key the row has now (the count's refusal is lost).

TEST_CASE(
    "model table: a refusal by the key the call was sent with lands on its cell after the row's other call "
    "renamed it",
    "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"editMode":"row")"));
    typeCell(h, 0, "label", "a");
    typeCell(h, 0, "count", "4");
    h.backend.clickCell(h.byTestId("Table", "t"), 1, columnIndex(h, "label"));
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenRow") == 1);
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 1);
    h.reply(h.dispatcher.last("Lims_EditSpecimenRow"), R"({"rows":{"rows":[{"key":9,"from":1}]}})");
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"),
            R"({"rows":{"rows":[],"failed":[{"key":1,"message":"No such row"}]}})");
    change(h, {1, 9});
    answerKeyed(h, 9);
    CHECK(cellMarks(h, 9, "count").contains('e'));
}

namespace {

// Types @p text into `count` of view row 0 and commits it.
void commitCount(TableHarness& h, std::string const& text) {
    int const table = h.byTestId("Table", "t");
    h.backend.clickCell(table, 0, columnIndex(h, "count"));
    h.settle();
    h.backend.typeInto(table, text);
    h.settle();
    h.backend.press(table, "Enter");
    h.settle();
}

}  // namespace

// Mutation: put the exception's own text on the cell -> a person reads an internal message, and no log line has it.
TEST_CASE("model table: an edit that failed inside says so in general words and logs the text",
          "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    LoggedLines const logged;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"enterMoves":"none")"));
    commitCount(h, "4");
    h.dispatcher.failWithMessage(h.dispatcher.last("Lims_EditSpecimenCount"), "index 7 is out of range");
    h.settle();
    REQUIRE(cellMarks(h, 1, "count") == "e");
    CHECK_FALSE(cellAccent(h, 1, "count").tooltip.empty());
    CHECK_FALSE(cellAccent(h, 1, "count").tooltip.contains("out of range"));
    CHECK(logged.hold("index 7 is out of range"));
}

// Mutation: move only the cells' edits to the new key -> the selection keeps a key no row has.
TEST_CASE("model table: a selected row an edit gives a new key stays selected", "[ui][table][edit][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"enterMoves":"none","selectionMode":"multiple")"));
    h.backend.clickRow(h.byTestId("Table", "t"), std::int64_t{1});
    h.settle();
    REQUIRE(elementValue(h, "t", "selection") == value("[1]"));
    commitCount(h, "4");
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"), R"({"rows":{"rows":[{"key":9,"from":1}]}})");
    CHECK(elementValue(h, "t", "selection") == value("[9]"));
}

// Mutation: retain the rows of runs only -> an edited row leaves the view it no longer matches.
TEST_CASE("model table: with retainChanged an edited row is asked for as one to keep",
          "[ui][table][edit][retain][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    auto const screen = mountEdits(h, editDoc(R"(,"enterMoves":"none","retainChanged":true,)"
                                              R"("filters":{"columns":{"count":{"include":[{"eq":"1"}]}}})"));
    commitCount(h, "4");
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"), R"({"rows":{"rows":[{"key":1}]}})");
    change(h, {1});
    CHECK(lastQuery(h).retain == std::vector<table::RowId>{table::RowId{std::int64_t{1}}});
}

// Mutations: an edit that holds nothing (a read after each answer); one that waits behind its row's earlier edit
// holding only once it is sent (a read between the two).
TEST_CASE("query hold: row edits in a row read the instance's queries once, after the last answer",
          "[ui][table][edit][hold][interpreter]") {
    using namespace morph::ui::testing;
    TableHarness h;
    addEditActions(h);
    h.extraActions.at("Lims_EditSpecimenCount")
        .second.effects->push_back({.kind = "changesInstance", .record = std::nullopt});
    std::string text = editDoc(R"(,"enterMoves":"none")");
    std::string_view const view = R"("view":)";
    text.insert(text.find(view), R"("queries":{"sum":{"model":"sample","action":"Lims_Sum"}},)");
    auto const screen = mountEdits(h, text);
    REQUIRE(h.dispatcher.count("Lims_Sum") == 1);
    h.reply(h.dispatcher.last("Lims_Sum"), "1");
    commitCount(h, "4");
    std::size_t const first = h.dispatcher.last("Lims_EditSpecimenCount");
    commitCount(h, "5");
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 1);  // the same row: it waits for its turn
    h.reply(first, R"({"rows":{"rows":[{"key":1}]}})");
    REQUIRE(h.dispatcher.count("Lims_EditSpecimenCount") == 2);
    CHECK(h.dispatcher.count("Lims_Sum") == 1);
    h.reply(h.dispatcher.last("Lims_EditSpecimenCount"), R"({"rows":{"rows":[{"key":1}]}})");
    CHECK(h.dispatcher.count("Lims_Sum") == 2);
}
