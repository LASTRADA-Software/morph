// SPDX-License-Identifier: Apache-2.0

// A model table's grid and what was typed in it but not saved: rows and columns that go, another session's formats, a
// change of the row's key, and a remount.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <morph/ui/grid_sources.hpp>
#include <morph/ui/locale_table.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../src/ui/edit_lanes.hpp"
#include "grid_test_support.hpp"

namespace {

using morph::test::grid::at;
using morph::test::grid::committedOk;
using morph::test::grid::ModelGridFixture;
using morph::test::grid::refusedWith;
using morph::test::grid::specimenRecord;
using morph::test::grid::specimenTableDescription;
using morph::ui::EditMode;
using morph::ui::Value;

morph::ui::Key key(std::int64_t value) { return morph::ui::Key{value}; }
morph::table::RowId row(std::int64_t value) { return morph::table::RowId{value}; }

// A session's formats of a locale.
std::shared_ptr<morph::ui::FormatContext const> formatOf(std::string const& locale) {
    morph::ui::FormatContext format;
    format.locale = locale;
    format.numeric = morph::ui::localeFacts(locale).numeric;
    return std::make_shared<morph::ui::FormatContext const>(std::move(format));
}

// The description without @p column.
morph::table::TableDescription without(std::string const& column) {
    morph::table::TableDescription description = specimenTableDescription();
    std::erase_if(description.columns, [&](auto const& one) { return one.info.id == column; });
    return description;
}

}  // namespace

// Mutation: reset the cell loaded for every session when the formats change (the typed "1,5" is read again as 12.50).
TEST_CASE("model grid: a change of the session's formats keeps what is typed and rewrites what is not", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    f.grid->focusCell(at(1, "mass"));
    f.grid->press("F2");
    REQUIRE(f.source->draft(key(1), "mass") == "12.50");
    SECTION("nothing typed") {
        f.source->setSessionFormat(formatOf("de"));
        CHECK(f.source->draft(key(1), "mass") == "12,50");
    }
    SECTION("a draft") {
        f.source->write(key(1), "mass", "7.5");
        f.source->setSessionFormat(formatOf("de"));
        CHECK(f.source->draft(key(1), "mass") == "7.5");
    }
    SECTION("no formats, or the ones it has, change nothing") {
        auto const german = formatOf("de");
        f.source->setSessionFormat(german);
        f.source->write(key(1), "mass", "7,5");
        f.source->setSessionFormat(german);
        f.source->setSessionFormat(nullptr);
        CHECK(f.source->draft(key(1), "mass") == "7,5");
    }
}

// Mutations: leave the cell open that an absent row held; forget the open cell of any row.
TEST_CASE("model grid: a row that is gone takes its drafts and its open cell with it, another's stay", "[ui][grid]") {
    ModelGridFixture f{{1, 2}, EditMode::Row};
    f.source->write(key(1), "label", "a");
    f.source->write(key(2), "label", "b");
    REQUIRE(f.source->text(key(2), "label") == "b");
    f.source->rowsAbsent(std::array{row(1)});
    CHECK(f.source->text(key(1), "label") == "L1");
    CHECK(f.source->text(key(2), "label") == "b");
    f.source->rowsAbsent(std::array{row(2)});
    CHECK(f.source->text(key(2), "label") == "L2");
    f.source->committed();
    f.source->commitHeld();
    CHECK(f.commits.sent.empty());
}

// Mutations: keep what a column holds after the description drops it; hand over the open editor's cell without its
// text.
TEST_CASE("model grid: what is not sent is handed over at a remount, without the columns that went", "[ui][grid]") {
    SECTION("cells") {
        ModelGridFixture f{{1, 2}};
        f.source->write(key(1), "label", "a");
        f.source->write(key(2), "remark", "b");
        auto unsent = f.source->takeUnsent();
        CHECK(unsent.held.empty());
        CHECK(unsent.resend.size() == 2);
        CHECK(f.commits.sent.empty());
        f.source->adopt(std::move(unsent));
        f.source->setDescription(without("remark"));
        CHECK(f.source->takeUnsent().resend.size() == 1);
    }
    SECTION("rows") {
        ModelGridFixture f{{1, 2}, EditMode::Row};
        f.source->write(key(1), "label", "a");
        f.source->write(key(1), "remark", "b");
        auto unsent = f.source->takeUnsent();
        REQUIRE(unsent.held.size() == 1);
        CHECK(unsent.held.begin()->second.size() == 2);
        f.source->adopt(std::move(unsent));
        f.source->setDescription(without("remark"));
        f.source->commitHeld();
        REQUIRE(f.commits.sent.size() == 1);
        REQUIRE(f.commits.sent.front().cells.size() == 1);
        CHECK(f.commits.sent.front().cells.front().column == "label");
    }
    SECTION("nothing typed hands over nothing") {
        ModelGridFixture f{{1}};
        f.grid->focusCell(at(1, "label"));
        f.grid->press("F2");
        auto const unsent = f.source->takeUnsent();
        CHECK(unsent.held.empty());
        CHECK(unsent.resend.empty());
    }
    SECTION("another instance's rows") {
        ModelGridFixture f{{1}};
        f.source->write(key(1), "label", "a");
        f.source->forgetRows();
        CHECK(f.source->text(key(1), "label") == "L1");
        CHECK(f.source->takeUnsent().resend.empty());
    }
    SECTION("another instance's rows, with an edit that waits its turn") {
        ModelGridFixture f{{1}};
        f.source->write(key(1), "label", "a");
        f.source->committed();
        f.source->write(key(1), "label", "b");
        f.source->committed();
        f.source->write(key(1), "remark", "typed");
        REQUIRE(f.commits.sent.size() == 1);
        std::vector<morph::table::RowEditRequest> const left = f.source->leaveRows();
        REQUIRE(left.size() == 1);
        CHECK(left.front().row == row(1));
        REQUIRE(left.front().cells.size() == 1);
        CHECK(left.front().cells.front().json == R"("b")");
        CHECK(f.source->text(key(1), "label") == "L1");
        CHECK(f.source->text(key(1), "remark") != "typed");
        CHECK(f.source->leaveRows().empty());
        // The key is another record's now: its commit does not wait for the one before.
        f.source->write(key(1), "label", "c");
        f.source->committed();
        CHECK(f.commits.sent.size() == 2);
    }
}

// Mutations: leave the open editor, the cells not committed or the cells to send again under the old key.
TEST_CASE("model grid: a row's new key takes along what is typed, open and refused in it", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    f.source->write(key(1), "label", "a");
    f.source->committed();
    REQUIRE(f.commits.sent.size() == 1);
    f.source->write(key(1), "remark", "b");
    f.source->write(key(2), "remark", "c");
    f.rows->rekey(row(1), row(9));
    f.source->moveKey(key(1), key(9));
    CHECK(f.source->text(key(9), "label") == "a");
    CHECK(f.source->text(key(9), "remark") == "b");
    CHECK(f.source->text(key(2), "remark") == "c");
    f.source->committed();
    // The row's first commit is still out under its old key, so its next one waits for that answer.
    REQUIRE(f.commits.sent.size() == 2);
    CHECK(f.commits.sent.at(1).row == row(2));
    f.commits.done.at(0)(committedOk());
    REQUIRE(f.commits.sent.size() == 3);
    CHECK(f.commits.sent.at(2).row == row(9));
    // To itself, nothing moves.
    std::size_t const moved = f.rows->moved.size();
    f.source->moveKey(key(9), key(9));
    CHECK(f.rows->moved.size() == moved);
}

// Mutation: show a held amount without its unit.
TEST_CASE("model grid: a held amount is shown in the unit it was typed in", "[ui][grid][units]") {
    ModelGridFixture f{{1, 2}};
    f.grid->focusCell(at(1, "weight"));
    f.grid->press("F2");
    f.source->write(key(1), "weight", "2");
    CHECK(f.source->text(key(1), "weight") == "2 kg");
    f.source->committed();
    CHECK(f.source->text(key(1), "weight") == "2 kg");
    // Emptied, it shows no unit of nothing; taken back, it is the held one.
    f.grid->focusCell(at(1, "weight"));
    f.grid->press("F2");
    f.source->write(key(1), "weight", "");
    CHECK(f.source->text(key(1), "weight").empty());
    f.grid->press("Escape");
    CHECK(f.source->text(key(1), "weight") == "2 kg");
}

// Mutations: put back the draft of before without what its answer said (no error); drop it because the newer draft has
// no error (L1).
TEST_CASE("model grid: Escape shows what an answer made of the cell while its editor was open", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    f.source->write(key(1), "label", "a");
    f.source->committed();
    REQUIRE(f.commits.done.size() == 1);
    f.grid->focusCell(at(1, "label"));
    f.grid->press("F2");
    f.source->write(key(1), "label", "ab");
    SECTION("refused") {
        f.commits.done.at(0)(refusedWith({{.column = "label", .message = "taken"}}));
        f.h.settle();
        f.grid->press("Escape");
        CHECK(f.source->text(key(1), "label") == "a");
        CHECK(f.source->error(key(1), "label") == "taken");
    }
    SECTION("refused for another cell") {
        f.commits.done.at(0)(refusedWith({}));
        f.h.settle();
        f.grid->press("Escape");
        CHECK(f.source->text(key(1), "label") == "a");
        CHECK_FALSE(f.source->error(key(1), "label").has_value());
    }
    SECTION("saved and fetched") {
        f.commits.done.at(0)(committedOk());
        morph::ui::ValueRecord saved = *specimenRecord(1).asRecord();
        saved.insert_or_assign("label", Value{std::string{"A"}});
        f.rows->refetch(row(1), Value{std::move(saved)});
        f.edits.rowFetched(row(1));
        f.h.settle();
        f.grid->press("Escape");
        CHECK(f.source->text(key(1), "label") == "A");
    }
    SECTION("saved, the row not fetched yet") {
        f.commits.done.at(0)(committedOk());
        f.h.settle();
        f.grid->press("Escape");
        CHECK(f.source->text(key(1), "label") == "a");
        CHECK_FALSE(f.source->error(key(1), "label").has_value());
    }
}

// Mutation: take a cell whose companion is not in the record for one that may be typed in.
TEST_CASE("model grid: a cell waits for the companion that may freeze it", "[ui][grid]") {
    ModelGridFixture f{{1, 2}};
    morph::ui::ValueRecord record = *specimenRecord(1).asRecord();
    record.erase("countFrozen");
    f.rows->refetch(row(1), Value{std::move(record)});
    f.source->touch();
    CHECK(f.source->readOnly(key(1), "count"));
    CHECK_FALSE(f.source->readOnly(key(2), "count"));
}

// Mutation: send a refused row's other cells never again, or though they were typed in since.
TEST_CASE("model grid: a refused row's cells go along with its next commit", "[ui][grid]") {
    ModelGridFixture f{{1, 2}, EditMode::Row};
    f.source->setLayout({"label", "remark", "count"});
    f.source->write(key(1), "label", "a");
    f.source->write(key(1), "remark", "b");
    f.source->committed();
    f.source->commitHeld();
    REQUIRE(f.commits.sent.size() == 1);
    REQUIRE(f.commits.sent.front().cells.size() == 2);
    f.commits.done.at(0)(refusedWith({{.column = "label", .message = "taken"}}));
    f.h.settle();
    CHECK(f.source->error(key(1), "label") == "taken");
    f.source->write(key(1), "label", "c");
    f.source->committed();
    f.source->commitHeld();
    REQUIRE(f.commits.sent.size() == 2);
    CHECK(f.commits.sent.at(1).cells.size() == 2);
}

// Mutations: send what waits under the key it was made with; send it at once in the new key's lane, though that one is
// busy; keep one order for every instance.
TEST_CASE("edit lanes: what waits follows its row to a new key, behind the edits made there", "[ui][grid]") {
    using morph::ui::detail::EditLanes;
    auto const lanes = std::make_shared<EditLanes>();
    std::vector<std::string> sent;
    std::vector<EditLanes::Settled> out;
    auto const edit = [&](std::string name) {
        return [&, name = std::move(name)](morph::table::RowId const& now, EditLanes::Settled settled) {
            sent.push_back(name + std::to_string(std::get<std::int64_t>(now)));
            out.push_back(std::move(settled));
        };
    };
    using Sent = std::vector<std::string>;
    lanes->add({"m.t", "shared:a", row(1)}, edit("first@"));
    lanes->add({"m.t", "shared:a", row(1)}, edit("second@"));
    lanes->add({"m.t", "shared:a", row(9)}, edit("there@"));
    lanes->add({"m.t", "shared:b", row(1)}, edit("other@"));
    REQUIRE(sent == Sent{"first@1", "there@9", "other@1"});
    SECTION("the same key") {
        out.at(0)(row(1));
        CHECK(sent.back() == "second@1");
        // Settled once: a completion called again sends nothing.
        lanes->add({"m.t", "shared:a", row(1)}, edit("third@"));
        CHECK(sent.back() == "second@1");
        out.at(3)(row(1));
        CHECK(sent.back() == "third@1");
        out.at(4)(row(1));
        CHECK_FALSE(lanes->empty());
        out.at(1)(row(9));
        out.at(2)(row(1));
        CHECK(lanes->empty());
    }
    SECTION("a new key") {
        out.at(0)(row(9));
        CHECK(sent.size() == 3);
        out.at(1)(row(9));
        CHECK(sent.back() == "second@9");
    }
}
