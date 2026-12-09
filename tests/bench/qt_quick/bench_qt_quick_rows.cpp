// SPDX-License-Identifier: Apache-2.0
//
// The Qt Quick table over document data: a `rows` table whose rows are state of a `ui/1` document, and a `collection`
// node whose rows come from a list reply. Hidden; run by tag on a Release build, in the offscreen window and the
// software scene graph the binary selects itself:
//
//   morph_bench_qt_quick_rows "[.benchmark]"
//
// The cases and what each measures:
//
//   U1, U2   a header click that sorts a table of 20,000 rows, and a rename of the row shown first in the sorted
//            table, each to the first frame that shows the result. The same cases as the WebAssembly page.
//   U5       a collection of 20,000 rows: the list's reply to the first frame, and the sort of its Name column.
//   R1       scrolling a 20,000-row table from top to bottom in fixed steps and then again from the top: the time of
//            one step against the rows scrolled and the rows measured so far.
//   R2       a table below the virtualisation threshold, at three sizes: mount, sort, one row added, removed and
//            moved, and every row removed.
//
// A time is the work from the click or the scroll to the end of the frame that follows it, on the software scene
// graph: CPU time on one machine, comparable between commits on that machine. Counts are what a run reproduces
// exactly and what gates.

#include <QQuickItem>
#include <QVariant>
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <morph/table/data_source.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench_qt_quick_harness.hpp"
#include "table/wide_table_model.hpp"

namespace {

using bench::qt_quick::Clock;
using bench::qt_quick::Harness;
using bench::qt_quick::millisSince;

constexpr char const* kSuite = "qt-quick";
constexpr std::size_t kRows = 20'000;

std::string jsonText(std::string const& text) {
    std::string out = "\"";
    for (char const character : text) {
        if (character == '"' || character == '\\') {
            out += '\\';
        }
        out += character;
    }
    return out + '"';
}

// The wide-table fixture's first 20,000 rows as a `rows` table's rows: `id`, `name` from the text column `t001` and
// `qty` from `i001`. `firstByName` is the id of the row a table shows first when sorted by name. The table orders
// text by its collator's sort key, which folds case and accents and so is not byte order: renaming any other row
// leaves the first row as it was.
struct Fixture {
    std::string items;
    std::string list;  // the same rows as a list reply
    std::int64_t firstByName = 0;
};

Fixture fixture() {
    bench::WideTableSource const source{{.rows = static_cast<std::int64_t>(kRows), .columns = 30, .seed = 1}};
    auto const snapshot = source.snapshot();
    auto const columns = source.columns();
    auto const index = [&](std::string_view id) {
        return static_cast<std::size_t>(std::ranges::find(columns, id, &morph::table::ColumnInfo::id) -
                                        columns.begin());
    };
    auto const name = index("t001");
    auto const qty = index("i001");
    auto const collator = morph::table::Services{}.collatorOrDefault();
    Fixture out;
    std::string smallest;
    for (std::size_t row = 0; row < snapshot->rowCount(); ++row) {
        std::string const text = morph::table::displayText(snapshot->cell(row, name));
        auto const quantity = snapshot->cell(row, qty);
        out.items +=
            std::format(R"({}{{"id":{},"name":{},"qty":{}}})", row == 0 ? "" : ",", row + 1, jsonText(text),
                        std::holds_alternative<std::monostate>(quantity) ? std::string{"null"}
                                                                         : morph::table::displayText(quantity));
        if (std::string const key = collator->sortKey(text); row == 0 || key < smallest) {
            smallest = key;
            out.firstByName = static_cast<std::int64_t>(row + 1);
        }
    }
    out.list = R"({"rows":[)" + out.items + "]}";
    return out;
}

// A table over state `items`, sortable on `name` by its own header, and a button that gives the row keyed @p renamed
// a name that sorts last. As tall as the window: a table given no height takes all its rows' height.
std::string rowsDocument(Fixture const& rows, std::int64_t renamed) {
    return std::format(R"({{
  "vocab": "ui/1", "id": "rowsBench",
  "state": {{ "items": {{ "init": {{ "lit": [{}] }} }} }},
  "view": {{ "kind": "column", "sizing": {{ "lit": {{ "height": {{ "stretch": 1 }} }} }}, "children": [
    {{ "kind": "button", "testId": "rename", "label": "rename",
       "onClick": {{ "set": "items", "value": {{ "map": {{ "ref": "items" }}, "as": "r", "to": {{ "if": [
         {{ "fn": "eq", "args": [ {{ "ref": "r.id" }}, {} ] }},
         {{ "obj": {{ "id": {{ "ref": "r.id" }}, "name": "zzzz", "qty": {{ "ref": "r.qty" }} }} }},
         {{ "ref": "r" }} ] }} }} }} }},
    {{ "kind": "table", "testId": "rows", "sizing": {{ "lit": {{ "height": {{ "stretch": 1 }} }} }},
       "rows": {{ "ref": "items" }},
       "columns": [ {{ "id": "id", "label": "Id" }}, {{ "id": "name", "label": "Name", "sortable": true }},
                    {{ "id": "qty", "label": "Qty" }} ] }} ] }} }})",
                       rows.items, renamed);
}

// Every item under @p root by the visual tree, which holds the cells a delegate made.
std::vector<QQuickItem*> visualDescendants(QQuickItem* root) {
    std::vector<QQuickItem*> out;
    std::vector<QQuickItem*> pending{root};
    while (!pending.empty()) {
        QQuickItem* const item = pending.back();
        pending.pop_back();
        for (QQuickItem* const child : item->childItems()) {
            out.push_back(child);
            pending.push_back(child);
        }
    }
    return out;
}

QQuickItem* descendantNamed(QQuickItem* root, QString const& name) {
    for (QQuickItem* const item : visualDescendants(root)) {
        if (item->objectName() == name) {
            return item;
        }
    }
    return nullptr;
}

// The texts of the first body row the table shows, left to right, joined by '|': the cells at the least vertical
// position below the header.
std::string firstRow(QQuickItem* table) {
    struct Cell {
        double y;
        double x;
        std::string text;
    };
    std::vector<Cell> cells;
    double headerBottom = 0;
    for (QQuickItem* const item : visualDescendants(table)) {
        QString const name = item->objectName();
        QPointF const at = item->mapToItem(table, QPointF{0, 0});
        if (name.startsWith(QStringLiteral("header"))) {
            headerBottom = std::max(headerBottom, at.y() + item->height());
            continue;
        }
        QVariant const text = item->property("text");
        if (!text.isValid() || !item->isVisible() || name == QStringLiteral("statusText") ||
            name == QStringLiteral("retry") || text.toString().isEmpty()) {
            continue;
        }
        cells.push_back({.y = at.y(), .x = at.x(), .text = text.toString().toStdString()});
    }
    double top = 1.0e18;
    for (Cell const& cell : cells) {
        if (cell.y >= headerBottom - 0.5) {
            top = std::min(top, cell.y);
        }
    }
    std::vector<Cell> row;
    for (Cell const& cell : cells) {
        if (std::abs(cell.y - top) < 1.0) {
            row.push_back(cell);
        }
    }
    std::ranges::sort(row, {}, &Cell::x);
    std::string out;
    for (Cell const& cell : row) {
        out += out.empty() ? "" : "|";
        out += cell.text;
    }
    return out;
}

// What one click on @p target costs: the time to the end of the owner's work, and the time to the first frame whose
// first row differs from the one before the click. A click that changes no first row within 600 frames fails the run,
// so a click that did nothing cannot pass for a fast one.
struct Shown {
    double handler = 0;
    double frame = 0;
};

Shown clickUntilFirstRowChanges(Harness& harness, QQuickItem& table, QQuickItem const& target) {
    harness.scene.settle();
    std::string const before = firstRow(&table);
    auto const began = Clock::now();
    harness.tap(target);
    harness.scene.owner().runAll();
    Shown shown;
    shown.handler = millisSince(began);
    for (int frames = 0; frames < 600; ++frames) {
        static_cast<void>(harness.frame());
        if (firstRow(&table) != before) {
            shown.frame = millisSince(began);
            return shown;
        }
    }
    FAIL("the first row did not change within 600 frames of the click");
    return shown;
}

}  // namespace

TEST_CASE("qt quick rows: U1 U2 a rows table of 20,000 over document state", "[.benchmark][rows]") {
    Fixture const rows = fixture();
    std::vector<double> sortHandler;
    std::vector<double> sortFrame;
    std::vector<double> renameHandler;
    std::vector<double> renameFrame;
    int realized = 0;
    for (int run = -1; run < 7; ++run) {
        Harness harness;
        auto const screen = harness.mount(rowsDocument(rows, rows.firstByName));
        QQuickItem* const table = Harness::itemOf(QStringLiteral("rows"));
        REQUIRE(table->property("totalRows").toInt() == static_cast<int>(kRows));
        realized = table->property("realizedCount").toInt();
        REQUIRE(realized > 0);
        REQUIRE(realized < static_cast<int>(kRows));
        QQuickItem* const header = descendantNamed(table, QStringLiteral("header1"));
        REQUIRE(header != nullptr);
        auto const sorted = clickUntilFirstRowChanges(harness, *table, *header);
        REQUIRE_FALSE(table->property("sortMarks").toMap().isEmpty());
        auto const renamed = clickUntilFirstRowChanges(harness, *table, *Harness::itemOf(QStringLiteral("rename")));
        if (run >= 0) {
            sortHandler.push_back(sorted.handler);
            sortFrame.push_back(sorted.frame);
            renameHandler.push_back(renamed.handler);
            renameFrame.push_back(renamed.frame);
        }
    }
    std::println("U1 sort on name: handler {:.1f} ms, frame {:.1f} ms; U2 rename: handler {:.1f} ms, frame {:.1f} ms",
                 morph::bench::summarize(sortHandler).median, morph::bench::summarize(sortFrame).median,
                 morph::bench::summarize(renameHandler).median, morph::bench::summarize(renameFrame).median);
    morph::bench::Case sort{kSuite, std::format("U1: rows {}", kRows)};
    sort.time("handler", sortHandler);
    sort.time("frame", sortFrame);
    sort.count("rows realized", realized);
    morph::bench::Case rename{kSuite, std::format("U2: rows {}", kRows)};
    rename.time("handler", renameHandler);
    rename.time("frame", renameFrame);
    rename.count("rows realized", realized);
}
