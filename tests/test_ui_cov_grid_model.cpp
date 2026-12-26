// SPDX-License-Identifier: Apache-2.0

// A model table's grid: the text of a cell by the kind of the value it holds, and the draft an editor opens with when
// the value does not fit the field.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/table/view_change.hpp>
#include <morph/ui/grid_sources.hpp>
#include <morph/ui/value.hpp>
#include <string>
#include <vector>

#include "grid_test_support.hpp"
#include "ui_table_model_support.hpp"
#include "ui_table_support.hpp"

namespace {

using namespace table_model_support;
using morph::test::grid::at;
using morph::test::grid::ModelGridFixture;
using morph::ui::Value;

}  // namespace

TEST_CASE("cov model grid: a cell shows the value it holds as its kind", "[ui][grid][cov]") {
    ModelGridFixture f{{1}};
    auto const shown = [&f](Value value) {
        morph::test::grid::setField(*f.rows, 1, "note", std::move(value));
        f.source->touch();
        return f.source->text(key(1), "note");
    };
    CHECK(shown(Value{true}) == "true");
    CHECK(shown(Value{std::int64_t{7}}) == "7");
    CHECK(shown(Value{morph::ui::Decimal{morph::table::parseDecimal("1.5").value()}}) == "1.5");
    CHECK(shown(Value{morph::ui::Quantity{.value = morph::table::parseDecimal("2").value(), .unit = "g"}}) == "2");
    CHECK(shown(Value{std::string{"text"}}) == "text");
    CHECK(shown(Value{morph::ui::ValueList{}}).empty());  // a list is no cell
    CHECK(shown(Value{}).empty());
}

TEST_CASE("cov model grid: an editor opens blank on a value its field cannot read", "[ui][grid][cov]") {
    // A fresh grid for each value: an editor keeps the value it first loaded for a row.
    auto const opened = [](std::string const& column, Value value) {
        ModelGridFixture f{{1}};
        morph::test::grid::setField(*f.rows, 1, column, std::move(value));
        f.source->touch();
        f.grid->focusCell(at(1, column));
        f.grid->press("F2");
        std::string draft = f.source->draft(key(1), column);
        f.grid->press("Escape");
        CHECK(f.commits.sent.empty());
        return draft;
    };
    CHECK(opened("day", Value{std::string{"junk"}}).empty());                // not a YYYY-MM-DD text
    CHECK(opened("day", Value{std::string{"2026-13-40"}}).empty());          // not a date
    CHECK(opened("day", Value{std::string{"2026-11-20"}}) == "2026-11-20");  // read as a day, shown as one
    CHECK(opened("at", Value{std::string{"junk"}}).empty());                 // not an instant
    auto const weight = [](std::string unit) {
        return Value{morph::ui::Quantity{.value = morph::table::parseDecimal("2").value(), .unit = std::move(unit)}};
    };
    CHECK(opened("weight", weight("m")).empty());      // a unit of another dimension
    CHECK(opened("weight", weight("kg")) == "2.000");  // the field's own unit
}

// Mutation: an editor left unchanged telling the source nothing (no `editorClosed` in `GridController::commit`): the
// source still names the cell open and shows its draft's "1" over the refetched row's 4.
TEST_CASE("model grid: a cell whose editor was left unchanged shows its row again", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    f.grid->focusCell(at(1, "count"));
    f.grid->press("F2");
    f.grid->focusCell(at(2, "count"));
    CHECK(f.commits.sent.empty());
    f.rows->refetch(morph::table::RowId{std::int64_t{1}}, morph::test::grid::specimenRecord(1, 4));
    CHECK(f.source->text(key(1), "count") == "4");
}

namespace {

using morph::table::ViewOp;

ViewOp op(ViewOp::Kind kind, std::size_t first, std::size_t count, std::size_t to = 0) {
    return ViewOp{.kind = kind, .first = first, .count = count, .to = to};
}

// The view indices the grid reads after the model's rows announce @p ops.
std::vector<std::int64_t> readAfter(std::vector<ViewOp> ops) {
    ModelGridFixture const f{{1, 2, 3, 4, 5, 6}};
    f.rows->readIndices.clear();
    f.rows->announceChange(std::move(ops));
    std::vector<std::int64_t> read = f.rows->readIndices;
    std::ranges::sort(read);
    return read;
}

}  // namespace

TEST_CASE("cov model grid: the rows a change brings are found through the operations that follow", "[ui][grid][cov]") {
    using Kind = ViewOp::Kind;
    using Indices = std::vector<std::int64_t>;
    CHECK(readAfter({op(Kind::Inserted, 1, 2)}) == Indices{1, 2});
    CHECK(readAfter({op(Kind::Changed, 4, 2)}) == Indices{4, 5});
    // A later removal takes a brought row with it, and moves the ones after it down.
    CHECK(readAfter({op(Kind::Inserted, 1, 2), op(Kind::Removed, 2, 1)}) == Indices{1});
    CHECK(readAfter({op(Kind::Inserted, 3, 2), op(Kind::Removed, 0, 1)}) == Indices{2, 3});
    CHECK(readAfter({op(Kind::Inserted, 1, 1), op(Kind::Removed, 3, 1)}) == Indices{1});  // one before it stays
    // A later insertion moves the brought rows from its place on up.
    CHECK(readAfter({op(Kind::Changed, 2, 1), op(Kind::Inserted, 0, 2)}) == Indices{0, 1, 4});
    CHECK(readAfter({op(Kind::Changed, 2, 1), op(Kind::Inserted, 5, 1)}) == Indices{2, 5});
    // A row changed twice is read once.
    CHECK(readAfter({op(Kind::Changed, 2, 2), op(Kind::Changed, 3, 2)}) == Indices{2, 3, 4});
    // A moved row takes its place; the rows between shift by one.
    CHECK(readAfter({op(Kind::Changed, 1, 1), op(Kind::Moved, 1, 1, 4)}) == Indices{4});
    CHECK(readAfter({op(Kind::Changed, 3, 1), op(Kind::Moved, 1, 1, 4)}) == Indices{2});
    CHECK(readAfter({op(Kind::Changed, 3, 1), op(Kind::Moved, 5, 1, 1)}) == Indices{4});
    CHECK(readAfter({op(Kind::Changed, 0, 1), op(Kind::Moved, 5, 1, 3)}) == Indices{0});
    CHECK(readAfter({op(Kind::Changed, 5, 1), op(Kind::Moved, 1, 1, 3)}) == Indices{5});
    // A reset forgets what came before it.
    CHECK(readAfter({op(Kind::Changed, 1, 2), op(Kind::Reset, 0, 0), op(Kind::Changed, 5, 1)}) == Indices{5});
}

TEST_CASE("cov model grid: cells held for a row follow it when the row's key changes", "[r2][ui][grid][cov]") {
    ModelGridFixture f{{1, 2}, morph::ui::EditMode::Row};
    f.grid->focusCell(at(1, "label"));
    f.grid->type("a");
    f.grid->press("Tab");
    f.grid->type("b");
    f.grid->press("Tab");
    f.rows->rekey(row(1), row(9));
    f.source->moveKey(key(1), key(9));
    f.grid->focusCell(at(2, "label"));  // focus leaves the row: its held cells are sent
    REQUIRE(f.commits.sent.size() == 1);
    CHECK(f.commits.sent.at(0).row == row(9));
    REQUIRE(f.commits.sent.at(0).cells.size() == 2);
    CHECK(f.commits.sent.at(0).cells.at(0).json == R"("a")");
    CHECK(f.commits.sent.at(0).cells.at(1).json == R"("b")");
}

// Mutation: the column's earlier commit removed only when the cell has a new one, which sends "a" and 9.
TEST_CASE("model grid: in row edit mode a commit taken back before the row is left is not sent", "[ui][grid]") {
    SECTION("back to the loaded value") {
        ModelGridFixture f{{1, 2}, morph::ui::EditMode::Row};
        f.grid->focusCell(at(1, "label"));
        f.grid->type("a");
        f.grid->press("Enter");
        f.grid->focusCell(at(1, "label"));
        f.grid->type("L1");
        f.grid->press("Enter");
        f.grid->focusCell(at(2, "label"));  // focus leaves the row
        CHECK(f.commits.sent.empty());
    }
    SECTION("to a value that does not encode") {
        ModelGridFixture f{{1, 2}, morph::ui::EditMode::Row};
        f.grid->focusCell(at(1, "count"));
        f.grid->type("9");
        f.grid->press("Enter");
        f.grid->focusCell(at(1, "count"));
        f.grid->type("11");  // over the action's maximum of 10
        f.grid->press("Enter");
        f.grid->focusCell(at(2, "count"));
        CHECK(f.commits.sent.empty());
    }
}

TEST_CASE("cov model grid: a cell dropped for a busy row is resent under the row's new key", "[r2][ui][grid][cov]") {
    ModelGridFixture f{{1, 2}, morph::ui::EditMode::Row};
    f.grid->focusCell(at(1, "label"));
    f.grid->type("a");
    f.grid->press("Tab");
    f.rows->rowStates.busyKeys(7, {row(1)});  // a document mutation's edit of row 1
    f.source->touch();
    f.grid->focusCell(at(2, "label"));
    CHECK(f.source->resends(key(1), "label"));
    f.rows->rekey(row(1), row(9));
    f.source->moveKey(key(1), key(9));
    CHECK(f.source->resends(key(9), "label"));
    CHECK_FALSE(f.source->resends(key(1), "label"));
}

// Mutation: `GridController::activate` starting again on the open cell (the typed 7 counts as what the cell held, and
// Enter sends nothing).
TEST_CASE("model grid: a double click in the open editor keeps what the cell held when it opened", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    f.grid->focusCell(at(1, "count"));
    f.grid->press("F2");
    f.source->write(key(1), "count", "7");
    f.grid->activate(at(1, "count"));
    f.grid->press("Enter");
    REQUIRE(f.commits.sent.size() == 1);
    CHECK(f.commits.sent.at(0).cells.at(0).json == "7");
}

// Mutation: paste and typing taking the start cell's column when the layout hides it (`a` lands in the hidden count).
TEST_CASE("model grid: a cell of a hidden column takes no text", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    f.grid->focusCell(at(1, "count"));
    f.source->setLayout({"label", "remark"});
    CHECK_FALSE(f.grid->focus().has_value());
    f.grid->type("4");
    f.grid->press("Enter");
    CHECK(f.commits.sent.empty());
}

// Mutation: a cell's session blanking a loaded reference its options do not list, or keeping the options fetched when
// the grid was built (the reference is sent as null when the cell is left; the row made since cannot be chosen).
TEST_CASE("model grid: opening a choice cell keeps a reference its options do not list and asks for them again",
          "[ui][grid]") {
    constexpr std::string_view kEditParent =
        R"({"type":"object","x-rowEditOf":"Lims_SampleModel.samples","properties":{"key":{"type":"integer"},)"
        R"("values":{"type":"object","properties":{"count":{"type":["integer","null"],"x-optionsAction":"ListSamples",)"
        R"("x-optionValue":"id","x-optionLabel":"name"}}}},"required":["key"]})";
    ModelGridFixture f{{6, 7}};
    std::string known = R"([{"id":1,"name":"One"}])";
    f.h.server.optionsWith([&known](auto const&) { return std::optional<std::string>{known}; });
    auto const row = std::make_shared<morph::forms::FormModel const>(
        morph::test::formsengine::modelOf("Lims_EditSpecimenRow", kEditParent));
    std::vector<morph::ui::ModelColumn> columns;
    columns.push_back(
        morph::ui::ModelColumn{.id = "count",
                               .edit = morph::table::EditInfo{.action = "Lims_EditSpecimenRow", .member = "count"},
                               .model = row,
                               .path = "values.count"});
    morph::ui::ModelGridSource source{f.rows, f.edits, std::move(columns), morph::ui::EditMode::Cell,
                                      morph::ui::ModelGridContext{.runtime = &f.h.rt,
                                                                  .choices = f.h.server.fetcher(),
                                                                  .session = {},
                                                                  .format = morph::ui::FormatContext{},
                                                                  .may = [](std::string_view) { return true; }}};
    source.setDescription(morph::test::grid::specimenTableDescription());
    morph::ui::GridController grid{f.h.rt, source, {}};
    f.h.settle();
    std::size_t const asked = f.h.server.fetches().size();
    grid.focusCell(at(6, "count"));
    grid.press("F2");
    f.h.settle();
    CHECK(f.h.server.fetches().size() == asked + 1);
    grid.press("Tab");
    f.h.settle();
    CHECK(f.commits.sent.empty());
}

// Mutation: a refused cell sent again only when its draft changed (Enter on the same value sends nothing).
TEST_CASE("model grid: a cell whose save failed is sent again with the same value", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    auto const enter = [&f] {
        f.grid->focusCell(at(1, "count"));
        f.grid->press("F2");
        f.source->write(key(1), "count", "5");
        f.grid->press("Enter");
        f.h.settle();
    };
    enter();
    REQUIRE(f.commits.sent.size() == 1);
    f.commits.done.at(0)(
        std::unexpected(std::vector<morph::table::FieldError>{{.column = "count", .message = "connection lost"}}));
    f.h.settle();
    enter();
    REQUIRE(f.commits.sent.size() == 2);
    CHECK(f.commits.sent.at(1).cells.at(0).json == "5");
}

// Mutation: the cells of a refused row commit that no error names forgotten once it settled (the label shows "a" and
// is never saved).
TEST_CASE("model grid: a refused row commit's other cells go with the row's next one", "[ui][grid]") {
    ModelGridFixture f{{1, 2}, morph::ui::EditMode::Row};
    auto const enter = [&f](std::string const& column, std::string const& text) {
        f.grid->focusCell(at(1, column));
        f.grid->press("F2");
        f.source->write(key(1), column, text);
        f.grid->press("Enter");
        f.h.settle();
    };
    enter("label", "a");
    enter("remark", "b");
    f.grid->focusCell(at(2, "label"));
    f.h.settle();
    REQUIRE(f.commits.sent.size() == 1);
    REQUIRE(f.commits.sent.at(0).cells.size() == 2);
    f.commits.done.at(0)(
        std::unexpected(std::vector<morph::table::FieldError>{{.column = "remark", .message = "too short"}}));
    f.h.settle();
    enter("remark", "bbb");
    f.grid->focusCell(at(2, "label"));
    f.h.settle();
    REQUIRE(f.commits.sent.size() == 2);
    std::vector<std::string> columns;
    for (morph::table::EditCell const& cell : f.commits.sent.at(1).cells) {
        columns.push_back(cell.column);
    }
    std::ranges::sort(columns);
    CHECK(columns == std::vector<std::string>{"label", "remark"});
}

// Mutation: a model table's cells keeping the number format they were made with (12.50 is shown and refused).
TEST_CASE("model grid: a cell follows a change of the session's number format", "[ui][grid]") {
    ModelGridFixture f{{1}};
    CHECK(f.source->draft(key(1), "mass") == "12.50");
    f.source->setSessionFormat(std::make_shared<morph::ui::FormatContext const>(morph::ui::FormatContext{
        .locale = "de", .numeric = morph::ui::withoutGrouping(morph::ui::localeFacts("de").numeric)}));
    f.h.settle();
    f.grid->focusCell(at(1, "mass"));
    f.grid->press("F2");
    CHECK(f.source->draft(key(1), "mass") == "12,50");
}
