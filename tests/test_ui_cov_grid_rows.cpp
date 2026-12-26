// SPDX-License-Identifier: Apache-2.0

// A grid's rows: what inserting, appending and deleting do to the focus and the selection, and the bounds that refuse
// them.

#include <catch2/catch_test_macros.hpp>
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

// Rows of at most two, and at least one.
std::string boundedSchema() {
    std::string schema{morph::test::grid::kSpecimens};
    auto const replaceOnce = [&schema](std::string const& from, std::string const& to) {
        REQUIRE(schema.contains(from));
        schema.replace(schema.find(from), from.size(), to);
    };
    replaceOnce(R"("minItems":0,"maxItems":5)", R"("minItems":1,"maxItems":2)");
    return schema;
}

}  // namespace

TEST_CASE("cov grid rows: inserting needs a focused row and goes above or below it", "[ui][grid][cov]") {
    GridFixture f{2};
    f.grid->insertRow(true);  // no focus: nowhere to insert
    CHECK(f.form->field("specimens").rows().size() == 2);
    f.grid->focusCell(at(1, "note"));
    f.grid->type("first");
    f.grid->press("Enter");
    f.grid->focusCell(at(1, "note"));
    f.grid->insertRow(true);
    REQUIRE(f.form->field("specimens").rows().size() == 3);
    CHECK(f.form->field("specimens[0].note").draft() == "first");
    CHECK(f.form->field("specimens[1].note").draft().empty());  // the new row sits below the focused one
    f.grid->focusCell(at(1, "note"));
    f.grid->insertRow(false);
    REQUIRE(f.form->field("specimens").rows().size() == 4);
    CHECK(f.form->field("specimens[0].note").draft().empty());  // and above it
    CHECK(f.form->field("specimens[1].note").draft() == "first");
}

TEST_CASE("cov grid rows: a grid at its most refuses a row, and one at its fewest refuses a deletion",
          "[ui][grid][cov]") {
    GridFixture f{2, ui::GridOptions{}, boundedSchema()};
    ui::RowOps const full = f.grid->rowOps();
    CHECK_FALSE(full.insert);
    CHECK(full.remove);
    CHECK(full.why == "A grid holds at most 2 rows");
    f.grid->focusCell(at(1, "note"));
    f.grid->insertRow(true);
    CHECK(f.form->field("specimens").rows().size() == 2);
    f.grid->addRow();
    CHECK(f.form->field("specimens").rows().size() == 2);
    f.grid->deleteRows();
    REQUIRE(f.form->field("specimens").rows().size() == 1);
    ui::RowOps const least = f.grid->rowOps();
    CHECK(least.insert);
    CHECK_FALSE(least.remove);
    CHECK(least.why == "A grid holds at least 1 rows");
    f.grid->focusCell(at(2, "note"));
    f.grid->deleteRows();
    CHECK(f.form->field("specimens").rows().size() == 1);
}

TEST_CASE("cov grid rows: fixed rows are neither inserted, appended nor deleted", "[ui][grid][cov]") {
    GridFixture f{2, ui::GridOptions{.rowsFixed = true}};
    f.grid->focusCell(at(1, "note"));
    f.grid->insertRow(true);
    f.grid->addRow();
    f.grid->deleteRows();
    CHECK(f.form->field("specimens").rows().size() == 2);
    ui::RowOps const ops = f.grid->rowOps();
    CHECK_FALSE(ops.insert);
    CHECK_FALSE(ops.remove);
    CHECK(ops.why.empty());
}

// Mutation: a form's rows always editable -> a list the form froze gains and loses rows.
TEST_CASE("cov grid rows: a list that is read-only takes no new row and gives none up", "[ui][grid][cov]") {
    GridFixture f{2};
    REQUIRE(f.grid->rowOps().insert);
    REQUIRE(f.grid->rowOps().remove);
    f.form->field("reviewer").text().set("Ada");
    f.h.settle();
    CHECK_FALSE(f.grid->rowOps().insert);
    CHECK_FALSE(f.grid->rowOps().remove);
    f.grid->focusCell(at(1, "note"));
    f.grid->insertRow(true);
    f.grid->addRow();
    f.grid->deleteRows();
    CHECK(f.form->field("specimens").rows().size() == 2);
}

TEST_CASE("cov grid rows: deleting the last row moves focus to the one before, and the only row leaves none",
          "[ui][grid][cov]") {
    GridFixture f{3};
    f.grid->focusCell(at(3, "note"));
    f.grid->type("kept");
    f.grid->press("Enter");
    f.grid->focusCell(at(3, "note"));
    f.grid->deleteRows();
    CHECK(f.form->field("specimens").rows().size() == 2);
    CHECK(f.grid->focus() == at(2, "note"));
    CHECK(f.grid->message() == "Deleted 1 row");
    f.grid->deleteRows();
    f.grid->deleteRows();
    CHECK(f.form->field("specimens").rows().empty());
    CHECK_FALSE(f.grid->focus().has_value());
    f.grid->deleteRows();  // nothing to delete
    CHECK(f.form->field("specimens").rows().empty());
}

TEST_CASE("cov grid rows: deleting the rows of a selection drops the selection and names the count",
          "[ui][grid][cov]") {
    GridFixture f{4};
    for (std::int64_t const key : {2, 3}) {
        f.grid->focusCell(at(key, "note"));
        f.grid->type("kept");
        f.grid->press("Enter");
    }
    f.grid->select(ui::CellRange{.anchor = at(2, "label"), .focus = at(3, "note")});
    f.grid->deleteRows();
    CHECK(f.form->field("specimens").rows().size() == 2);
    CHECK_FALSE(f.grid->selection().has_value());
    CHECK(f.grid->message() == "Deleted 2 rows");
    f.grid->undo();
    CHECK(f.form->field("specimens").rows().size() == 4);
}

TEST_CASE("cov grid rows: enter and tab past the last row append one when the grid appends", "[ui][grid][cov]") {
    GridFixture f{1, ui::GridOptions{.appendRows = true}};
    f.grid->focusCell(at(1, "note"));
    f.grid->type("a");
    f.grid->press("Enter");
    REQUIRE(f.form->field("specimens").rows().size() == 2);
    CHECK(f.grid->focus() == at(2, "note"));  // the same column, in the new row
    f.grid->focusCell(at(2, "note"));
    CHECK(f.grid->press("Tab") == ui::KeyOutcome::Handled);
    CHECK(f.form->field("specimens").rows().size() == 3);
    CHECK(f.grid->focus().has_value());
}

TEST_CASE("cov grid rows: enter past the last row appends nothing in a grid that does not append", "[ui][grid][cov]") {
    GridFixture f{1};
    f.grid->focusCell(at(1, "note"));
    f.grid->type("a");
    f.grid->press("Enter");
    CHECK(f.form->field("specimens").rows().size() == 1);
    CHECK(f.grid->press("Tab") == ui::KeyOutcome::FocusNext);
}

namespace {

// Shows the rows whose label is `kept` alone.
void keepLabel(GridFixture& f, std::string kept) {
    table::FilterEntry entry;
    entry.oneOf = std::vector<std::string>{std::move(kept)};
    table::FilterSpec filter;
    filter.columns["label"] = table::ColumnFilter{.combine = table::Combine::Any, .include = {entry}, .exclude = {}};
    REQUIRE(f.source->view().setFilter(std::move(filter)).has_value());
}

}  // namespace

// Mutation: the view built again only when the engine tells a change (no row is shown, however many are added).
TEST_CASE("cov grid rows: a row added while the filter matches nothing is shown", "[ui][grid][cov]") {
    GridFixture f{1};
    keepLabel(f, "none such");
    REQUIRE(f.source->rowCount() == 0);
    int told = 0;
    f.source->view().onChange([&told](table::ViewChange const&) { ++told; });
    f.form->field("specimens").addRow();
    f.h.settle();
    CHECK(f.source->rowCount() == 1);
    CHECK(told > 0);
    f.form->field("specimens").addRow();
    f.source->view().sync();  // taken in at once, as a grid's own operations do
    CHECK(f.source->rowCount() == 2);
}

// The filter rejects the added row, so the engine's view does not hold it: an edit of it is no change of the engine's,
// yet a summary of the shown rows depends on it. Mutation: the engine's changes passed on alone (nothing is told).
TEST_CASE("cov grid rows: an edit of an added row the filter rejects is told", "[ui][grid][cov]") {
    GridFixture f{1};
    keepLabel(f, "none such");
    f.form->field("specimens").addRow();
    f.h.settle();
    REQUIRE(f.source->rowCount() == 1);
    std::vector<table::ViewOp> ops;
    f.source->view().onChange([&ops](table::ViewChange const& change) { ops = change.ops; });
    f.form->field("specimens[1].mass").text().set("4,00");
    f.h.settle();
    REQUIRE(ops.size() == 1);
    CHECK(ops.front().kind == table::ViewOp::Kind::Changed);
    CHECK(ops.front().count == 1);
}

// Mutation: `formatOf` leaving the form's display offset out (a date-time is shown in UTC, its editor in the zone).
TEST_CASE("cov grid rows: a form's formatting carries its display offset", "[ui][grid][cov]") {
    morph::test::formsengine::Harness h;
    auto const east = h.session("Lims_RecordSpecimens", morph::test::grid::kSpecimens,
                                forms::FormSessionOptions{.displayOffsetMinutes = 120});
    CHECK(ui::formatOf(*east).utcOffsetMinutes == 120);
}

// Mutation: tell the offer's list by its rows alone -> the row of one record is put into the next, whose list is empty
// too.
TEST_CASE("cov grid rows: undo puts deleted rows back only into the record they came from", "[ui][grid][cov]") {
    GridFixture f{1};
    f.grid->focusCell(at(1, "note"));
    f.grid->deleteRows();
    REQUIRE(f.form->field("specimens").rows().empty());
    f.form->prefill(R"({"sampleId":2,"specimens":[]})");
    f.h.settle();
    f.grid->undo();
    CHECK(f.form->field("specimens").rows().empty());
}
