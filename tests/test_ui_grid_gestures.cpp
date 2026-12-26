// SPDX-License-Identifier: Apache-2.0

// Random gestures in a form's grid, each held to what it may change: an edit its own cell, a fill and a clear the
// selected cells, a removal nothing once it is undone, and any of them nothing while the grid is frozen.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <morph/ui/grid.hpp>
#include <morph/ui/grid_sources.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "grid_test_support.hpp"

namespace {

using morph::test::grid::GridFixture;
using morph::test::grid::keysOf;
using morph::ui::CellRange;
using morph::ui::CellRef;
using morph::ui::Key;

constexpr std::size_t kMaxRows = 5;  // the schema's `maxItems`
constexpr std::array<std::string_view, 4> kEditable{"label", "mass", "volume", "note"};

// A row's key and the drafts of its editable cells, in `kEditable`'s order.
struct Row {
    Key key;
    std::array<std::string, 4> cells;
};

std::vector<Row> rowsOf(GridFixture const& f) {
    std::vector<Row> out;
    for (Key const& key : keysOf(*f.source)) {
        Row row{.key = key, .cells = {}};
        for (std::size_t at = 0; at < kEditable.size(); ++at) {
            row.cells.at(at) = f.source->draft(key, kEditable.at(at));
        }
        out.push_back(std::move(row));
    }
    return out;
}

// The rows as text, one a line.
std::string shown(std::vector<Row> const& rows) {
    std::string out;
    for (Row const& row : rows) {
        out += std::format("{}:", std::get<std::int64_t>(row.key));
        for (std::string const& cell : row.cells) {
            out += " [" + cell + "]";
        }
        out += "\n";
    }
    return out;
}

}  // namespace

// Mutations: an edit written to the row now at the place the cell had; Escape leaving what was typed; an undone
// removal putting its rows back last or without their drafts; a fill over a cell of another column; a paste or an
// insert past the rows the schema allows; any gesture taking effect in a frozen grid.
TEST_CASE("form grid: each gesture changes what it is for and nothing beside it", "[ui][grid][gestures]") {
    std::uint32_t const seed = GENERATE(1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U);
    CAPTURE(seed);
    GridFixture f{3};
    std::string clipboard;
    f.grid->useClipboard([&clipboard] { return std::optional{clipboard}; });
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same gestures on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    std::string done;
    auto const press = [&](std::string_view chord) {
        static_cast<void>(f.grid->press(chord));
        f.h.settle();
    };
    for (int step = 0; step < 80; ++step) {
        std::vector<Row> const before = rowsOf(f);
        REQUIRE(before.size() <= kMaxRows);
        if (before.empty()) {
            f.grid->addRow();
            f.h.settle();
            done += "add\n";
            CHECK(rowsOf(f).size() == 1);
            continue;
        }
        std::size_t const row = below(before.size());
        std::size_t const column = below(kEditable.size());
        std::size_t const lastRow = row + below(before.size() - row);
        CellRef const cell{.key = before.at(row).key, .column = std::string{kEditable.at(column)}};
        CellRef const corner{.key = before.at(lastRow).key, .column = cell.column};
        std::string const text = std::format("{},{}", below(90), below(10));
        std::vector<Row> expected = before;
        std::size_t const what = below(10);
        done += std::format("{} row {} to {}, {} \"{}\"\n", what, row, lastRow, cell.column, text);
        bool const frozen = below(5) == 0;
        if (frozen) {
            f.form->field("reviewer").text().set("someone");
            f.h.settle();
            done += "frozen\n";
        }
        INFO(done);
        f.grid->select(std::nullopt);
        f.grid->focusCell(cell);
        switch (what) {
            case 0:
            case 1:
                f.grid->type(text);
                press(what == 0 ? "Enter" : "Tab");
                expected.at(row).cells.at(column) = text;
                break;
            case 2:
                f.grid->type(text);
                press("Escape");
                break;
            case 3:
                press("F2");
                press("Enter");
                break;
            case 4:
                f.grid->select(CellRange{.anchor = cell, .focus = corner});
                press("Ctrl+D");
                for (std::size_t at = row; at <= lastRow; ++at) {
                    expected.at(at).cells.at(column) = before.at(row).cells.at(column);
                }
                break;
            case 5:
                f.grid->select(CellRange{.anchor = corner, .focus = cell});
                press("Delete");
                for (std::size_t at = row; at <= lastRow; ++at) {
                    expected.at(at).cells.at(column).clear();
                }
                break;
            case 6:
                clipboard = std::format("{0}\n{0}", text);
                press("Ctrl+V");
                expected.at(row).cells.at(column) = text;
                if (row + 1 < before.size()) {
                    expected.at(row + 1).cells.at(column) = text;
                }
                break;
            case 7:
                press("Ctrl+-");
                if (!frozen) {
                    CHECK(rowsOf(f).size() == before.size() - 1);
                }
                f.grid->undo();
                f.h.settle();
                // Undoing is offered for what is lost, and a blank row loses nothing.
                if (std::ranges::all_of(before.at(row).cells, &std::string::empty)) {
                    expected.erase(expected.begin() + static_cast<std::ptrdiff_t>(row));
                }
                break;
            case 8:
                press("Ctrl+-");
                expected.erase(expected.begin() + static_cast<std::ptrdiff_t>(row));
                break;
            default: {
                press("Ctrl+Shift+=");
                std::vector<Row> now = rowsOf(f);
                CHECK(now.size() == (frozen ? before.size() : std::min(before.size() + 1, kMaxRows)));
                std::erase_if(now, [&](Row const& one) {
                    return std::ranges::find(before, one.key, &Row::key) == before.end();
                });
                CHECK(shown(now) == shown(before));
                expected = rowsOf(f);
                break;
            }
        }
        std::vector<Row> after = rowsOf(f);
        // A paste below the last row may add one; what it adds holds what was pasted.
        if (what == 6 && after.size() == expected.size() + 1) {
            CHECK(after.back().cells.at(column) == text);
            after.pop_back();
        }
        CHECK(shown(after) == shown(frozen ? before : expected));
        if (std::optional<CellRef> const focus = f.grid->focus()) {
            CHECK(f.source->positionOf(focus->key).has_value());
        }
        if (std::optional<CellRange> const range = f.grid->selection()) {
            CHECK(f.source->positionOf(range->anchor.key).has_value());
            CHECK(f.source->positionOf(range->focus.key).has_value());
        }
        if (frozen) {
            f.form->field("reviewer").text().set("");
            f.h.settle();
        }
    }
}

// Mutation: `undo` not asking whether the rows can be edited (the row is back in the frozen grid).
TEST_CASE("form grid: an undo puts no row back into a grid that became read-only", "[ui][grid][gestures]") {
    GridFixture f{2};
    f.grid->focusCell(morph::test::grid::at(1, "label"));
    f.grid->type("kept");
    f.grid->press("Enter");
    f.grid->focusCell(morph::test::grid::at(1, "label"));
    f.grid->deleteRows();
    f.h.settle();
    REQUIRE(f.source->rowCount() == 1);
    f.form->field("reviewer").text().set("someone");
    f.h.settle();
    f.grid->undo();
    CHECK(f.source->rowCount() == 1);
    f.form->field("reviewer").text().set("");
    f.h.settle();
    f.grid->undo();
    REQUIRE(f.source->rowCount() == 2);
    CHECK(f.source->draft(Key{std::int64_t{1}}, "label") == "kept");
}
