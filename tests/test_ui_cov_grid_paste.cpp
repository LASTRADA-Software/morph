// SPDX-License-Identifier: Apache-2.0

// Paste, fill down and clear over a grid of a form: where a paste starts, what it counts as dropped, and the rows it
// appends.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/ui/grid.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "grid_test_support.hpp"

namespace {

using morph::test::grid::at;
using morph::test::grid::GridFixture;
using namespace morph;

}  // namespace

TEST_CASE("cov grid paste: a paste of more values than the grid takes writes nothing", "[ui][grid][cov]") {
    GridFixture f{3, ui::GridOptions{.maxPasteCells = 3}};
    f.grid->focusCell(at(1, "label"));
    ui::PasteResult const result = f.grid->paste("a\tb\nc\td");
    CHECK(result.written == 0);
    CHECK(f.form->field("specimens[0].label").draft().empty());
    CHECK(f.grid->message() == "A paste holds at most 3 values");
}

TEST_CASE("cov grid paste: with no focus a paste starts at the corner of the selection", "[ui][grid][cov]") {
    GridFixture f{3};
    f.grid->select(ui::CellRange{.anchor = at(3, "note"), .focus = at(2, "label")});
    ui::PasteResult const result = f.grid->paste("x");
    CHECK(result.written == 1);
    CHECK(f.form->field("specimens[1].label").draft() == "x");  // the top left of the rectangle
    CHECK(f.form->field("specimens[2].note").draft().empty());
}

TEST_CASE("cov grid paste: with neither focus nor selection a paste starts at the first cell", "[ui][grid][cov]") {
    GridFixture f{2};
    ui::PasteResult const result = f.grid->paste("x\ty");
    CHECK(result.written == 2);
    CHECK(f.form->field("specimens[0].label").draft() == "x");
    CHECK(f.form->field("specimens[0].mass").draft() == "y");
}

TEST_CASE("cov grid paste: lines past the last row and cells past the last column are counted and dropped",
          "[ui][grid][cov]") {
    GridFixture f{2};
    f.grid->focusCell(at(2, "volume"));
    ui::PasteResult const result = f.grid->paste("1\t2\t3\t4\t5\n6\t7");
    CHECK(result.written == 2);  // volume and note; density and limit are read-only
    CHECK(result.readOnly == 2);
    CHECK(result.pastColumns == 1);  // the fifth cell of the first line
    CHECK(result.pastRows == 2);     // the second line has no row to land on
    CHECK(f.grid->message() == ui::pasteMessage(result));
    CHECK(f.form->field("specimens[1].note").draft() == "4");
    CHECK(f.form->field("specimens").rows().size() == 2);
}

TEST_CASE("cov grid paste: a grid that appends takes the lines past the last row as new rows up to its bound",
          "[ui][grid][cov]") {
    std::string schema{morph::test::grid::kSpecimens};
    schema.replace(schema.find(R"("maxItems":5)"), std::string_view{R"("maxItems":5)"}.size(), R"("maxItems":3)");
    GridFixture f{2, ui::GridOptions{.appendRows = true}, schema};
    f.grid->focusCell(at(2, "label"));
    ui::PasteResult const result = f.grid->paste("a\nb\nc");
    CHECK(result.written == 2);   // row 2 and the one appended
    CHECK(result.pastRows == 1);  // the third row would pass the bound
    REQUIRE(f.form->field("specimens").rows().size() == 3);
    CHECK(f.form->field("specimens[2].label").draft() == "b");
}

TEST_CASE("cov grid fill: fill down copies the top cell of each column down and skips cells it may not write",
          "[ui][grid][cov]") {
    GridFixture f{3};
    f.grid->focusCell(at(1, "label"));
    f.grid->paste("top\t1\t2");
    f.grid->select(ui::CellRange{.anchor = at(1, "label"), .focus = at(3, "volume")});
    f.grid->fillDown();
    for (std::string const path : {"specimens[1]", "specimens[2]"}) {
        CHECK(f.form->field(path + ".label").draft() == "top");
        CHECK(f.form->field(path + ".mass").draft() == "1");
        CHECK(f.form->field(path + ".volume").draft() == "2");
    }
    f.grid->undo();
    f.grid->select(ui::CellRange{.anchor = at(1, "label"), .focus = at(1, "volume")});
    f.grid->fillDown();  // one row: nothing to fill
    CHECK(f.form->field("specimens[2].label").draft() == "top");
}

TEST_CASE("cov grid fill: a fill that changes nothing leaves the rows alone", "[ui][grid][cov]") {
    GridFixture f{2};
    f.grid->select(ui::CellRange{.anchor = at(1, "label"), .focus = at(2, "label")});
    f.grid->fillDown();  // both blank already
    CHECK(f.form->field("specimens[1].label").draft().empty());
}

TEST_CASE("cov grid clear: clearing a selection blanks the cells it may write", "[ui][grid][cov]") {
    GridFixture f{2};
    f.grid->focusCell(at(1, "label"));
    f.grid->paste("a\t1\t2\n b\t3\t4");
    f.grid->select(ui::CellRange{.anchor = at(1, "label"), .focus = at(2, "volume")});
    f.grid->clear();
    for (std::string const path : {"specimens[0]", "specimens[1]"}) {
        CHECK(f.form->field(path + ".label").draft().empty());
        CHECK(f.form->field(path + ".mass").draft().empty());
        CHECK(f.form->field(path + ".volume").draft().empty());
    }
    f.grid->clear();  // nothing left to clear
    CHECK(f.form->field("specimens[0].label").draft().empty());
}

TEST_CASE("cov grid clear: with no selection the focused cell alone is cleared", "[ui][grid][cov]") {
    GridFixture f{2};
    f.grid->focusCell(at(1, "label"));
    f.grid->paste("keep\n\nlost");
    f.grid->focusCell(at(2, "label"));
    f.grid->clear();
    CHECK(f.form->field("specimens[0].label").draft() == "keep");
    CHECK(f.form->field("specimens[1].label").draft().empty());
}

namespace {

// Rows of a mass in g or kg (g canonical, one place; kg three), a list, an enum and a note.
constexpr std::string_view kKinds = R"({"type":"object","title":"Kinds","properties":{
  "rows":{"type":"array","title":"Rows","x-order":0,"items":{"type":"object","properties":{
    "mass":{"type":["object","null"],"title":"Mass","x-decimalPlaces":1,"ExtUnits":{"unitAscii":"g","unitUnicode":"g"},
            "x-unitAlternatives":[{"id":"kg","display":"kg","decimals":3,"num":1000,"den":1}],"x-order":0},
    "tags":{"type":["array","null"],"title":"Tags","items":{"type":"string"},"x-order":1},
    "unit":{"enum":["g","12",null],"title":"Unit","x-order":2}}}}}})";

std::vector<ui::GridColumn> kindColumns() {
    std::vector<ui::GridColumn> columns;
    for (std::string const id : {"mass", "tags", "unit"}) {
        columns.push_back(ui::GridColumn{.id = id, .label = id, .field = id, .value = {}});
    }
    return columns;
}

morph::test::grid::GridSpec kindsOf(std::string body, std::vector<ui::GridColumn> columns = kindColumns()) {
    return {.schema = std::string{kKinds},
            .body = std::move(body),
            .array = "rows",
            .columns = std::move(columns),
            .options = {}};
}

// Copies a cell of row 1 and pastes it into row 2.
void copyDown(GridFixture& f, std::string const& column) {
    f.grid->select(ui::CellRange{.anchor = at(1, column), .focus = at(1, column)});
    std::string const copied = f.grid->copy();
    f.grid->select(ui::CellRange{.anchor = at(2, column), .focus = at(2, column)});
    f.grid->focusCell(at(2, column));
    CAPTURE(copied);
    CHECK(f.grid->paste(copied).written == 1);
    f.h.settle();
}

}  // namespace

// Mutation: `copied` writing the canonical amount with no unit (1.5 kg is pasted into a cell in kg as 1500 kg), or
// `pasteField` leaving the unit in the draft (the cell is refused).
TEST_CASE("cov grid paste: a copied amount is pasted as the same amount, whatever unit each cell is in",
          "[ui][grid][cov]") {
    GridFixture f{kindsOf(R"({"rows":[{},{}]})")};
    forms::FieldState& first = f.form->field("rows[0].mass");
    forms::FieldState& second = f.form->field("rows[1].mass");
    first.switchUnit(1);
    first.text().set("1,5");
    f.h.settle();
    CHECK(f.source->text(ui::Key{std::int64_t{1}}, "mass") == "1,500 kg");
    copyDown(f, "mass");
    CHECK(f.json("rows[1].mass") == f.json("rows[0].mass"));
    // From the canonical unit into a cell entered in kg.
    first.switchUnit(0);
    second.switchUnit(1);
    copyDown(f, "mass");
    CHECK(second.unit().peek() == 0);
    CHECK(f.json("rows[1].mass") == f.json("rows[0].mass"));
}

// Mutation: `block` naming no cell while there is no rectangle (the copy is empty, and the table writes the cell's
// shown text, 1,5 without its unit).
TEST_CASE("cov grid paste: a copy of the focused cell alone names its amount's unit", "[ui][grid][cov]") {
    GridFixture f{kindsOf(R"({"rows":[{},{}]})")};
    f.form->field("rows[0].mass").text().set("1,5");
    f.form->field("rows[1].mass").switchUnit(1);
    f.h.settle();
    f.grid->focusCell(at(1, "mass"));
    REQUIRE_FALSE(f.grid->selection().has_value());
    CHECK(f.grid->copy() == "1,5 g\n");
    f.grid->focusCell(at(2, "mass"));
    CHECK(f.grid->paste("1,5 g\n").written == 1);
    f.h.settle();
    CHECK(f.json("rows[1].mass") == f.json("rows[0].mass"));
}

// Mutation: a copy of a list or an enum writing the cell's display text, pasted as the draft.
TEST_CASE("cov grid paste: a list and an enum are pasted as the values they were copied from", "[ui][grid][cov]") {
    GridFixture f{kindsOf(R"({"rows":[{"tags":["red"],"unit":"g"},{}]})")};
    copyDown(f, "tags");
    CHECK(f.json("rows[1].tags") == R"(["red"])");
    copyDown(f, "unit");
    CHECK(f.json("rows[1].unit") == R"("g")");
    f.form->field("rows[0].unit").text().set(R"("12")");  // text that spells a number stays text
    f.h.settle();
    copyDown(f, "unit");
    CHECK(f.json("rows[1].unit") == R"("12")");
}

// Mutation: `showAtPlaces` leaving the draft as it is (row 1 is refused, row 2 reads 1,23).
TEST_CASE("cov grid paste: a loaded amount is shown at its row's places from its exact value", "[ui][grid][cov]") {
    std::vector<ui::GridColumn> columns = kindColumns();
    columns.front().decimals = [](forms::RowState const& row) {
        return std::optional<std::uint32_t>{row.key() == 1 ? 0U : 3U};
    };
    GridFixture f{kindsOf(R"({"rows":[{"mass":{"num":2,"den":1,"dp":1}},{"mass":{"num":1234,"den":1000,"dp":3}}]})",
                          std::move(columns))};
    f.h.settle();
    CHECK(f.form->field("rows[0].mass").draft() == "2");
    CHECK_FALSE(f.form->field("rows[0].mass").error().get().has_value());
    CHECK(f.form->field("rows[1].mass").draft() == "1,234");
    CHECK_FALSE(f.form->modified("rows#2.mass"));
}

// Mutation: `switchUnit` converting the text of a loaded amount (1449.46 g reads 1449.5, and 1.450 in kg).
TEST_CASE("cov grid paste: a unit overlay converts a loaded amount from its exact value", "[ui][grid][cov]") {
    std::vector<ui::GridColumn> columns = kindColumns();
    columns.front().unit = [](forms::RowState const&) { return std::optional<std::string>{"kg"}; };
    GridFixture f{kindsOf(R"({"rows":[{"mass":{"num":144946,"den":100,"dp":1}}]})", std::move(columns))};
    f.h.settle();
    forms::FieldState& mass = f.form->field("rows[0].mass");
    REQUIRE(mass.unit().peek() == 1);
    CHECK(mass.draft() == "1,449");
    CHECK_FALSE(f.form->modified("rows#1.mass"));
    mass.switchUnit(0);  // still the loaded value, so nothing was lost on the way
    CHECK(mass.draft() == "1.449,5");
    mass.text().set("7,0");
    mass.switchUnit(1);  // a draft the user typed is converted as text
    CHECK(mass.draft() == "0,007");
}

// Mutation: `fieldText` reading the places alone.
TEST_CASE("cov grid paste: a grid column keeps its display settings", "[ui][grid][cov]") {
    std::vector<ui::GridColumn> columns = kindColumns();
    columns.front().display.grouping = true;
    columns.front().display.padPlaces = false;
    columns.front().display.empty = "-";
    columns.front().display.labels = {{.operand = "0", .text = "none"}};
    GridFixture f{kindsOf(R"({"rows":[{"mass":{"num":12500,"den":1,"dp":1}},{},{"mass":{"num":0,"den":1,"dp":1}}]})",
                          std::move(columns))};
    ui::FormatContext const format{.locale = "de", .numeric = ui::localeFacts("de").numeric};
    f.source->setFormat(format);
    f.h.settle();
    CHECK(f.source->text(ui::Key{std::int64_t{1}}, "mass") == "12.500");
    CHECK(f.source->text(ui::Key{std::int64_t{2}}, "mass") == "-");
    CHECK(f.source->text(ui::Key{std::int64_t{3}}, "mass") == "none");
    // The clipboard holds what the cell takes, not how the column shows it.
    CHECK(f.source->copied(ui::Key{std::int64_t{2}}, "mass").empty());
    CHECK(f.source->copied(ui::Key{std::int64_t{3}}, "mass") == "0,0 g");
}

// Mutation: lines joined by line breaks with none after the last (the block ends in a blank line a paste drops, and
// the value it would clear stays).
TEST_CASE("cov grid paste: a copied block's last row is one also when it is blank", "[ui][grid][cov]") {
    GridFixture f{3};
    f.form->field("specimens[0].label").text().set("top");
    f.form->field("specimens[2].label").text().set("stays?");
    f.h.settle();
    f.grid->select(ui::CellRange{.anchor = at(1, "label"), .focus = at(2, "label")});
    std::string const copied = f.grid->copy();
    CHECK(copied == "top\n\n");
    f.grid->select(ui::CellRange{.anchor = at(2, "label"), .focus = at(2, "label")});
    f.grid->focusCell(at(2, "label"));
    CHECK(f.grid->paste(copied).written == 2);
    CHECK(f.form->field("specimens[1].label").draft() == "top");
    CHECK(f.form->field("specimens[2].label").draft().empty());
}

// Mutation: `keyChords` naming Escape whatever is open (the key a dialog closes on stops at the grid).
TEST_CASE("cov grid keys: Escape is the grid's own only while an editor is open", "[ui][grid][cov]") {
    GridFixture f{1};
    f.grid->focusCell(at(1, "label"));
    CHECK_FALSE(std::ranges::contains(f.grid->keyChords(), "Escape"));
    f.grid->press("F2");
    CHECK(std::ranges::contains(f.grid->keyChords(), "Escape"));
}

// Mutation: a typed character taken as the draft of any cell (the date's becomes "7" and the choice's an option that
// is none).
TEST_CASE("cov grid keys: a character typed on a date opens its editor with it, and on a choice opens it alone",
          "[ui][grid][cov]") {
    std::string schema = morph::test::grid::specimensWithChoices();
    std::string_view const note = R"("note":{"type":["string","null"],"title":"Note","x-order":5})";
    schema.replace(
        schema.find(note), note.size(),
        std::string{note} + R"(,"sampled":{"type":["string","null"],"format":"date","title":"Sampled","x-order":8})");
    GridFixture f{1, {}, schema};
    f.grid->focusCell(at(1, "sampled"));
    f.grid->type("7");
    CHECK(f.grid->editing() == at(1, "sampled"));
    CHECK(f.form->field("specimens[0].sampled").draft().empty());
    CHECK(f.grid->takeTyped() == "7");
    f.grid->press("Escape");
    f.grid->focusCell(at(1, "unit"));
    f.grid->type("k");
    CHECK(f.grid->editing() == at(1, "unit"));
    CHECK(f.form->field("specimens[0].unit").draft().empty());
    CHECK(f.grid->takeTyped().empty());
}

// Mutation: `focus()` naming the cell of a row the view does not show (Ctrl+- deletes the row the filter hides).
TEST_CASE("cov grid rows: with every row filtered away the grid has no focused cell and deletes nothing",
          "[ui][grid][cov]") {
    GridFixture f{2};
    f.form->field("specimens[0].label").text().set("a");
    f.h.settle();
    f.grid->focusCell(at(1, "label"));
    REQUIRE(f.source->view()
                .setFilter(table::FilterSpec{
                    .columns = {{"label", table::ColumnFilter{.include = {table::FilterEntry{.eq = "zz"}}}}}})
                .has_value());
    f.h.settle();
    REQUIRE(f.source->rowCount() == 0);
    CHECK_FALSE(f.grid->focus().has_value());
    f.grid->press("Ctrl+-");
    CHECK(f.form->field("specimens").rows().size() == 2);
}

// Mutation: write a choice's pasted text as its value when no options were fetched, and leave it at that: the label
// stays the draft, and the body would send "Copper" for grade 7.
TEST_CASE("cov grid paste: an option's label pasted before the options are fetched becomes its value",
          "[ui][grid][cov]") {
    constexpr std::string_view kGrades = R"({"type":"object","title":"Grades","properties":{
      "rows":{"type":"array","title":"Rows","x-order":0,"items":{"type":"object","properties":{
        "grade":{"type":["integer","null"],"title":"Grade","x-optionsAction":"Lims_ListGrades",
                 "x-optionValue":"id","x-optionLabel":"name"}}}}}})";
    std::vector<morph::ui::GridColumn> columns;
    columns.push_back(morph::ui::GridColumn{.id = "grade", .label = "Grade", .field = "grade", .value = {}});
    GridFixture f{morph::test::grid::GridSpec{.schema = std::string{kGrades},
                                              .body = R"({"rows":[{},{}]})",
                                              .array = "rows",
                                              .columns = std::move(columns),
                                              .options = {}}};
    f.h.server.optionsWith([](auto const&) {
        return std::optional<std::string>{R"([{"id":3,"name":"Steel"},{"id":7,"name":"Copper"}])"};
    });
    f.grid->focusCell(at(1, "grade"));
    f.grid->paste("Copper\n9\n");
    f.h.settle();
    CHECK(f.json("rows[0].grade") == "7");
    CHECK_FALSE(f.form->field("rows[0].grade").error().peek().has_value());
}
