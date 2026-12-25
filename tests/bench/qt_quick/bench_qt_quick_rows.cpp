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
//   R2       a table below the virtualisation threshold, at 100, 200 and 400 rows: mount, sort, one row added and
//   removed,
//            and every row removed; and the same changes on a table over rows the author's code gives, which also
//            moves a row.
//
// A time is the work from the click or the scroll to the end of the frame that follows it, on the software scene
// graph: CPU time on one machine, comparable between commits on that machine. Counts are what a run reproduces
// exactly and what gates.

#include <QJSValue>
#include <QQuickItem>
#include <QVariant>
#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <morph/reactive/signal.hpp>
#include <morph/table/data_source.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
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
// The rows of the authored table of R1: its scroll step costs time in the rows measured, so a table of kRows would
// take minutes to scroll once.
constexpr std::size_t kAuthoredRows = 2'000;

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
std::vector<QQuickItem*> visualDescendants(QQuickItem const* root) {
    std::vector<QQuickItem*> out;
    std::vector<QQuickItem const*> pending{root};
    while (!pending.empty()) {
        QQuickItem const* const item = pending.back();
        pending.pop_back();
        QList<QQuickItem*> const children = item->childItems();
        out.insert(out.end(), children.begin(), children.end());
        pending.insert(pending.end(), children.begin(), children.end());
    }
    return out;
}

QQuickItem* descendantNamed(QQuickItem const* root, QString const& name) {
    for (QQuickItem* const item : visualDescendants(root)) {
        if (item->objectName() == name) {
            return item;
        }
    }
    return nullptr;
}

// The texts of the first body row the table shows, left to right, joined by '|': the cells whose middle is the least
// below the header. A row centres its cells, so a button and a text of one row, of different heights, share their
// middle and not their top.
std::string firstRow(QQuickItem const* table) {
    struct Cell {
        double y;  // the middle of the cell
        double x;
        std::string text;
    };
    std::vector<Cell> cells;
    double headerBottom = 0;
    for (QQuickItem const* const item : visualDescendants(table)) {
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
        cells.push_back({.y = at.y() + item->height() / 2, .x = at.x(), .text = text.toString().toStdString()});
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

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the table whose first row is watched, then the button to click.
Shown clickUntilFirstRowChanges(Harness& harness, QQuickItem const& table, QQuickItem const& target) {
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
        QQuickItem const* const table = Harness::itemOf(QStringLiteral("rows"));
        REQUIRE(table->property("totalRows").toInt() == static_cast<int>(kRows));
        realized = table->property("realizedCount").toInt();
        REQUIRE(realized > 0);
        REQUIRE(std::cmp_less(realized, kRows));
        QQuickItem const* const header = descendantNamed(table, QStringLiteral("header1"));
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

namespace {

// A `collection` node over the corpus's sample list: the document of the interpreter's own collection case, on the
// Qt Quick backend.
constexpr std::string_view kCollectionDocument = R"({
  "vocab": "ui/1", "id": "bench",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "view": { "kind": "collection", "model": "sample", "action": "Lims_ListSamples" } })";

}  // namespace

TEST_CASE("qt quick rows: U5 a collection of 20,000 rows: reply and sort", "[.benchmark][rows]") {
    Fixture const rows = fixture();
    std::vector<double> replies;
    std::vector<double> sortHandler;
    std::vector<double> sortFrame;
    int realized = 0;
    for (int run = -1; run < 7; ++run) {
        Harness harness{morph::ui::testing::corpusCatalog()};
        auto const screen = harness.mount(std::string{kCollectionDocument});
        auto const call = harness.dispatcher.last("Lims_ListSamples");
        auto const began = bench::qt_quick::Clock::now();
        harness.dispatcher.reply(call, rows.list);
        harness.scene.settle();
        static_cast<void>(harness.frame());
        double const replied = bench::qt_quick::millisSince(began);
        QQuickItem const* const table = Harness::itemOf(QStringLiteral("collection_rows"));
        REQUIRE(table->property("totalRows").toInt() == static_cast<int>(kRows));
        realized = table->property("realizedCount").toInt();
        REQUIRE(realized > 0);
        QQuickItem const* const header = descendantNamed(table, QStringLiteral("header1"));
        REQUIRE(header != nullptr);
        auto const sorted = clickUntilFirstRowChanges(harness, *table, *header);
        if (run >= 0) {
            replies.push_back(replied);
            sortHandler.push_back(sorted.handler);
            sortFrame.push_back(sorted.frame);
        }
    }
    std::println("U5 collection of 20,000: reply to frame {:.1f} ms; sort handler {:.1f} ms, frame {:.1f} ms",
                 morph::bench::summarize(replies).median, morph::bench::summarize(sortHandler).median,
                 morph::bench::summarize(sortFrame).median);
    morph::bench::Case reply{kSuite, std::format("U5: collection of {}: the list's reply to the first frame", kRows)};
    reply.time("frame", replies);
    reply.count("rows realized", realized);
    morph::bench::Case sort{kSuite, std::format("U5: collection of {}: sort on Name", kRows)};
    sort.time("handler", sortHandler);
    sort.time("frame", sortFrame);
}

namespace {

constexpr std::size_t kBuckets = 8;

// One pass over the table from its top to its bottom, a fixed number of rows a step: per bucket of rows scrolled, the
// time the property write took (the handlers of `contentY`, which run inside it) and the time of the frame after it.
struct Pass {
    std::vector<std::vector<double>> handler = std::vector<std::vector<double>>(kBuckets);
    std::vector<std::vector<double>> frame = std::vector<std::vector<double>>(kBuckets);
    std::vector<int> measured = std::vector<int>(kBuckets, 0);
};

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the rows of the table, the rows to scroll through, then the
// rows a step moves, as the cases state them.
Pass scrollPass(Harness& harness, QQuickItem const& table, QQuickItem& flick, std::size_t rows, std::size_t reach,
                std::size_t rowsPerStep, double stepPixels) {
    Pass pass;
    flick.setProperty("contentY", 0.0);
    static_cast<void>(harness.frame());
    std::size_t const kRowsPerBucket = rows / kBuckets;
    double position = 0;
    for (std::size_t step = 0; step * rowsPerStep < reach; ++step) {
        double const bottom = std::max(0.0, flick.property("contentHeight").toReal() - flick.height());
        position = std::min(bottom, position + stepPixels);
        std::size_t const bucket = std::min(kBuckets - 1, step * rowsPerStep / kRowsPerBucket);
        auto const began = Clock::now();
        flick.setProperty("contentY", position);
        pass.handler[bucket].push_back(millisSince(began));
        pass.frame[bucket].push_back(harness.frame());
        bool const lastOfBucket = (step + 1) * rowsPerStep / kRowsPerBucket > bucket;
        if (lastOfBucket || position >= bottom) {
            pass.measured[bucket] = table.property("measuredIndices").value<QJSValue>().property("length").toInt();
        }
        if (position >= bottom) {
            break;
        }
    }
    return pass;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

// Scrolls @p table from top to bottom, then through the rows of its first bucket again, and records, per bucket of
// rows scrolled, the time of a step and the rows the table has measured by the end of the bucket. The first pass grows
// that number from the rows in view towards every row; the second starts from the top with the first pass's rows
// measured, so it is the first pass's first bucket at a larger number of measured rows.
void scrollTwice(Harness& harness, QQuickItem const& table, std::string_view kind, std::size_t rows,
                 std::size_t rowsPerStep) {
    auto* const flick = table.findChild<QQuickItem*>(QStringLiteral("flick"));
    REQUIRE(flick != nullptr);
    REQUIRE(table.property("totalRows").toInt() == static_cast<int>(rows));
    REQUIRE(table.property("realizedCount").toInt() < static_cast<int>(rows));
    double const rowHeight = flick->property("contentHeight").toReal() / static_cast<double>(rows);
    REQUIRE(rowHeight > 0);
    double const stepPixels = rowHeight * static_cast<double>(rowsPerStep);
    std::println(
        "\nR1 ({}): {} rows, {} rows a step\n\n| pass | rows scrolled | measured | step p50 ms | frame p50 ms "
        "|\n|---|---:|---:|---:|---:|",
        kind, rows, rowsPerStep);
    for (int passNumber = 1; passNumber <= 2; ++passNumber) {
        Pass const pass = scrollPass(harness, table, *flick, rows, passNumber == 1 ? rows : rows / kBuckets,
                                     rowsPerStep, stepPixels);
        for (std::size_t bucket = 0; bucket < kBuckets; ++bucket) {
            if (pass.frame[bucket].empty()) {
                continue;
            }
            std::size_t const scrolled = (bucket + 1) * (rows / kBuckets);
            auto const rowsScrolled = static_cast<double>(scrolled);
            morph::bench::Case bench{kSuite, "R1 scroll step against rows measured"};
            bench.param("table", kind)
                .param("rows", static_cast<double>(rows))
                .param("rows per step", static_cast<double>(rowsPerStep))
                .param("rows scrolled", rowsScrolled)
                .param("pass", passNumber);
            bench.time("handler", pass.handler[bucket]);
            bench.time("frame", pass.frame[bucket]);
            bench.count("rows measured", pass.measured[bucket], "count", 0.05);
            std::println("| {} | {} | {} | {:.2f} | {:.2f} |", passNumber, rowsScrolled, pass.measured[bucket],
                         morph::bench::summarize(pass.handler[bucket]).median,
                         morph::bench::summarize(pass.frame[bucket]).median);
        }
    }
}

}  // namespace

// A table of a document, whose rows the table engine orders: it draws what the mount realizes and measures no row,
// so the number of rows measured stays 0 however far it scrolls.
TEST_CASE("qt quick rows: R1 a scroll step of a document table", "[.benchmark][rows]") {
    Fixture const rows = fixture();
    Harness harness;
    auto const screen = harness.mount(rowsDocument(rows, rows.firstByName));
    scrollTwice(harness, *Harness::itemOf(QStringLiteral("rows")), "document", kRows, 8);
}

namespace {

// A row of a table the author's code gives rows to: ids, and a text for each column.
struct AuthoredRow {
    std::int64_t id = 0;
    std::vector<std::string> cells;
};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the rows, then the columns, as the cases state them.
std::vector<AuthoredRow> authoredRows(std::size_t rows, std::size_t columns) {
    std::vector<AuthoredRow> out;
    out.reserve(rows);
    for (std::size_t row = 0; row < rows; ++row) {
        AuthoredRow item{.id = static_cast<std::int64_t>(row + 1), .cells = {}};
        for (std::size_t column = 0; column < columns; ++column) {
            item.cells.push_back(std::format("{:05}", ((row * 48'271) + (column * 104'729)) % 99'991));
        }
        out.push_back(std::move(item));
    }
    return out;
}

// A table over rows the author's code gives, as tall as the window: the rows of a table below the threshold are all
// realized and the rows of one above it are windowed, and it measures the rows it realizes.
morph::ui::Node authoredTable(morph::reactive::Signal<std::vector<AuthoredRow>> const& rows, std::size_t columns) {
    std::vector<morph::ui::TableColumn> heads;
    heads.reserve(columns);
    for (std::size_t column = 0; column < columns; ++column) {
        heads.push_back({.label = std::format("C{}", column)});
    }
    return morph::ui::table<AuthoredRow>(
        std::move(heads), [&rows] { return rows.get(); },
        [](AuthoredRow const& row) { return morph::ui::Key{row.id}; },
        [columns](morph::reactive::Signal<AuthoredRow> const& row) {
            std::vector<morph::ui::Node> cells;
            cells.reserve(columns);
            for (std::size_t column = 0; column < columns; ++column) {
                cells.push_back(morph::ui::text({.text = [&row, column] { return row.get().cells[column]; }}));
            }
            return cells;
        },
        {.common = {.layout = {.height = morph::ui::Sizing::stretch(1)}}});
}

}  // namespace

// The same scroll on a table over rows the author's code gives. Below the virtualisation threshold it would realize
// every row, so this one is above it, where the table measures the rows it has realized.
TEST_CASE("qt quick rows: R1 a scroll step of an authored table", "[.benchmark][rows]") {
    Harness harness;
    morph::reactive::Signal<std::vector<AuthoredRow>> const rows{harness.scene.runtime(),
                                                                 authoredRows(kAuthoredRows, 3)};
    morph::ui::Mounted const mounted{harness.scene.runtime(), harness.scene.backend(), authoredTable(rows, 3)};
    harness.scene.settle();
    static_cast<void>(harness.frame());
    scrollTwice(harness, morph::qt_quick::testing::Scene::itemOf(mounted.root()), "authored", kAuthoredRows, 40);
}

namespace {

constexpr std::size_t kSmallColumns = 10;
// The sizes of the tables below the threshold. A change costs time that grows faster than the rows, so a table of
// the threshold's size takes minutes to mount a few times over.
constexpr std::array<std::size_t, 3> kSmallSizes{100, 200, 400};
constexpr std::array<std::size_t, 3> kClearSizes{25, 50, 100};
// The authored table reconciles in time that grows faster than its rows, so it is measured at smaller sizes.
constexpr std::array<std::size_t, 3> kAuthoredSizes{25, 50, 100};

std::string smallRow(std::string_view id, std::size_t seed) {
    std::string row = std::format(R"({{"id":{})", id);
    for (std::size_t column = 1; column < kSmallColumns; ++column) {
        row += std::format(R"(,"c{}":"v{:05}")", column, ((seed * 48'271) + (column * 104'729)) % 99'991);
    }
    return row + '}';
}

// A table of @p rows rows and ten columns below the virtualisation threshold, with a button for each change of its
// rows: one appended, the first removed, all removed, and the rows sorted. Appended rows take ids from
// state `next`, which no row of the table holds.
std::string smallDocument(std::size_t rows) {
    std::string items;
    for (std::size_t row = 0; row < rows; ++row) {
        items += (row == 0 ? "" : ",") + smallRow(std::to_string(row + 1), row);
    }
    std::string columns = R"({"id":"id","label":"Id"})";
    std::string fresh = R"("id":{"ref":"next"})";
    for (std::size_t column = 1; column < kSmallColumns; ++column) {
        columns += std::format(R"(,{{"id":"c{0}","label":"C{0}","sortable":true}})", column);
        fresh += std::format(R"(,"c{}":"new")", column);
    }
    return std::format(R"({{
  "vocab": "ui/1", "id": "smallRows",
  "state": {{ "items": {{ "init": {{ "lit": [{}] }} }}, "next": {{ "init": {} }}, "order": {{ "init": {{ "lit": [] }} }} }},
  "view": {{ "kind": "column", "sizing": {{ "lit": {{ "height": {{ "stretch": 1 }} }} }}, "children": [
    {{ "kind": "button", "testId": "append", "label": "append", "onClick": [
       {{ "set": "items", "value": {{ "fn": "concatLists", "args": [ {{ "ref": "items" }}, {{ "list": [ {{ "obj": {{ {} }} }} ] }} ] }} }},
       {{ "set": "next", "value": {{ "fn": "add", "args": [ {{ "ref": "next" }}, 1 ] }} }} ] }},
    {{ "kind": "button", "testId": "remove", "label": "remove",
       "onClick": {{ "set": "items", "value": {{ "fn": "slice", "args": [ {{ "ref": "items" }}, 1 ] }} }} }},
    {{ "kind": "button", "testId": "sort", "label": "sort", "onClick": {{ "set": "order", "value": {{ "lit": [ {{ "column": "c1", "direction": "desc" }} ] }} }} }},
    {{ "kind": "button", "testId": "clear", "label": "clear",
       "onClick": {{ "set": "items", "value": {{ "lit": [] }} }} }},
    {{ "kind": "table", "testId": "rows", "sizing": {{ "lit": {{ "height": {{ "stretch": 1 }} }} }},
       "rows": {{ "ref": "items" }}, "sort": {{ "ref": "order" }}, "columns": [ {} ] }} ] }} }})",
                       items, rows + 1, fresh, columns);
}

// The rows the table holds and the rows it has realized.
struct Held {
    int total = 0;
    int realized = 0;
};

// The rows a table has made widgets for: every row below the threshold, and the window above it.
int rowsHeld(QQuickItem const& table) {
    return static_cast<int>(std::ranges::count_if(
        visualDescendants(&table), [](QQuickItem const* item) { return item->property("rowKey").isValid(); }));
}

Held heldBy(QQuickItem const& table) {
    return Held{.total = table.property("totalRows").toInt(), .realized = table.property("realizedCount").toInt()};
}

}  // namespace

// A table below the virtualisation threshold, 400 rows at most, over state: what each change of its rows costs at
// three sizes. A change that left the table as it was would time an empty path, so every sample asserts the rows
// the table holds afterwards.
TEST_CASE("qt quick rows: R2 a rows table below the threshold: mount, sort and one row changed",
          "[.benchmark][rows]") {
    std::println(
        "\nR2: ten columns below the threshold, click to the end of the frame\n\n"
        "| rows | mount ms | sort ms | add ms | remove ms | clear ms "
        "|\n|---:|---:|---:|---:|---:|---:|");
    for (std::size_t const size : kSmallSizes) {
        std::string const document = smallDocument(size);
        auto const rowsParam = static_cast<double>(size);
        std::vector<double> mounts;
        std::vector<double> sorts;
        std::vector<double> clears;
        int realized = 0;
        for (int run = -1; run < 5; ++run) {
            Harness harness;
            auto const began = Clock::now();
            auto const screen = harness.mount(document);
            double const mounted = millisSince(began);
            QQuickItem const* const table = Harness::itemOf(QStringLiteral("rows"));
            REQUIRE(std::cmp_equal(heldBy(*table).total, size));
            realized = heldBy(*table).realized;
            REQUIRE(realized > 0);
            double const sorted =
                clickUntilFirstRowChanges(harness, *table, *Harness::itemOf(QStringLiteral("sort"))).frame;
            double const cleared = harness.clickTimed(QStringLiteral("clear"));
            REQUIRE(heldBy(*table).total == 0);
            if (run >= 0) {
                mounts.push_back(mounted);
                sorts.push_back(sorted);
                clears.push_back(cleared);
            }
        }
        // One row added and then removed on one mounted table. The removed row is the first, which
        // shifts every row after it; the added one is the last.
        std::vector<double> adds;
        std::vector<double> removes;
        {
            Harness harness;
            auto const screen = harness.mount(document);
            QQuickItem const* const table = Harness::itemOf(QStringLiteral("rows"));
            for (int run = -2; run < 10; ++run) {
                double const added = harness.clickTimed(QStringLiteral("append"));
                REQUIRE(heldBy(*table).total == static_cast<int>(size) + 1);
                double const removed = harness.clickTimed(QStringLiteral("remove"));
                REQUIRE(std::cmp_equal(heldBy(*table).total, size));
                if (run >= 0) {
                    adds.push_back(added);
                    removes.push_back(removed);
                }
            }
        }
        std::println("| {} | {:.1f} | {:.1f} | {:.1f} | {:.1f} | {:.1f} |", size,
                     morph::bench::summarize(mounts).median, morph::bench::summarize(sorts).median,
                     morph::bench::summarize(adds).median, morph::bench::summarize(removes).median,
                     morph::bench::summarize(clears).median);
        auto const record = [&](char const* name, std::vector<double> const& samples) {
            morph::bench::Case bench{kSuite, std::string{"R2 rows table below the threshold: "} + name};
            bench.param("table", "document")
                .param("rows", rowsParam)
                .param("columns", static_cast<double>(kSmallColumns));
            bench.time("frame", samples);
            if (std::string_view{name} == "mount") {
                bench.count("rows realized", realized);
            }
        };
        record("mount", mounts);
        record("sort", sorts);
        record("one row added", adds);
        record("one row removed", removes);
        record("every row removed", clears);
    }
}

// The same changes on a table over rows the author's code gives, which is mounted a row at a time and reconciled
// when the rows change: a row added, removed or moved, the rows reversed (what ordering them by a column does), and
// every row removed.
TEST_CASE("qt quick rows: R2 an authored table below the threshold: mount and one row changed", "[.benchmark][rows]") {
    std::println(
        "\nR2 (authored): ten columns below the threshold, change to the end of the frame\n\n"
        "| rows | mount ms | add ms | remove ms | move ms | reverse ms "
        "|\n|---:|---:|---:|---:|---:|---:|");
    for (std::size_t const size : kAuthoredSizes) {
        auto const initial = authoredRows(size, kSmallColumns);
        // Runs @p change on the rows signal and times it to the end of the frame, as a click on a document's button
        // is.
        auto const timedChange = [](Harness& harness, auto& rows, auto const& change) {
            harness.scene.settle();
            auto const began = Clock::now();
            rows.set(change(rows.get()));
            harness.scene.settle();
            static_cast<void>(harness.frame());
            return millisSince(began);
        };
        std::vector<double> mounts;
        std::vector<double> reverses;
        for (int run = -1; run < 5; ++run) {
            Harness harness;
            morph::reactive::Signal<std::vector<AuthoredRow>> rows{harness.scene.runtime(), initial};
            auto const began = Clock::now();
            morph::ui::Mounted const mounted{harness.scene.runtime(), harness.scene.backend(),
                                             authoredTable(rows, kSmallColumns)};
            harness.scene.settle();
            static_cast<void>(harness.frame());
            double const mountMillis = millisSince(began);
            QQuickItem const& table = morph::qt_quick::testing::Scene::itemOf(mounted.root());
            REQUIRE(rowsHeld(table) == static_cast<int>(size));
            double const reversed = timedChange(harness, rows, [](std::vector<AuthoredRow> current) {
                std::ranges::reverse(current);
                return current;
            });
            REQUIRE(rowsHeld(table) == static_cast<int>(size));
            if (run >= 0) {
                mounts.push_back(mountMillis);
                reverses.push_back(reversed);
            }
        }
        std::vector<double> adds;
        std::vector<double> removes;
        std::vector<double> moves;
        {
            Harness harness;
            morph::reactive::Signal<std::vector<AuthoredRow>> rows{harness.scene.runtime(), initial};
            morph::ui::Mounted const mounted{harness.scene.runtime(), harness.scene.backend(),
                                             authoredTable(rows, kSmallColumns)};
            harness.scene.settle();
            static_cast<void>(harness.frame());
            QQuickItem const& table = morph::qt_quick::testing::Scene::itemOf(mounted.root());
            std::int64_t nextId = static_cast<std::int64_t>(size) + 1;
            for (int run = -2; run < 10; ++run) {
                double const added = timedChange(harness, rows, [&nextId](std::vector<AuthoredRow> current) {
                    current.push_back(
                        AuthoredRow{.id = nextId++, .cells = std::vector<std::string>(kSmallColumns, "new")});
                    return current;
                });
                REQUIRE(rowsHeld(table) == static_cast<int>(size) + 1);
                double const removed = timedChange(harness, rows, [](std::vector<AuthoredRow> current) {
                    current.erase(current.begin());
                    return current;
                });
                REQUIRE(rowsHeld(table) == static_cast<int>(size));
                double const moved = timedChange(harness, rows, [](std::vector<AuthoredRow> current) {
                    std::ranges::rotate(current, current.begin() + 1);
                    return current;
                });
                REQUIRE(rowsHeld(table) == static_cast<int>(size));
                if (run >= 0) {
                    adds.push_back(added);
                    removes.push_back(removed);
                    moves.push_back(moved);
                }
            }
        }
        std::println("| {} | {:.1f} | {:.1f} | {:.1f} | {:.1f} | {:.1f} |", size,
                     morph::bench::summarize(mounts).median, morph::bench::summarize(adds).median,
                     morph::bench::summarize(removes).median, morph::bench::summarize(moves).median,
                     morph::bench::summarize(reverses).median);
        auto const record = [&](char const* name, std::vector<double> const& samples) {
            morph::bench::Case bench{kSuite, std::string{"R2 rows table below the threshold: "} + name};
            bench.param("table", "authored")
                .param("rows", static_cast<double>(size))
                .param("columns", static_cast<double>(kSmallColumns));
            bench.time("frame", samples);
        };
        record("mount", mounts);
        record("one row added", adds);
        record("one row removed", removes);
        record("one row moved", moves);
        record("rows reversed", reverses);
    }
}

// Rows removed from a table at once, at sizes small enough to finish: the time grows with the square of the rows, so a
// table of a few hundred rows takes minutes to empty.
TEST_CASE("qt quick rows: R2 an authored table: rows removed at once", "[.benchmark][rows]") {
    std::println(
        "\nR2 (authored): rows removed at once, change to the end of the frame\n\n| rows | ten removed ms | every row "
        "removed ms |\n|---:|---:|---:|");
    for (std::size_t const size : kClearSizes) {
        // One fresh table per sample: the first ten rows removed, or every row.
        auto const removal = [size](std::size_t count) {
            std::vector<double> samples;
            for (int run = -1; run < 3; ++run) {
                Harness harness;
                morph::reactive::Signal<std::vector<AuthoredRow>> rows{harness.scene.runtime(),
                                                                       authoredRows(size, kSmallColumns)};
                morph::ui::Mounted const mounted{harness.scene.runtime(), harness.scene.backend(),
                                                 authoredTable(rows, kSmallColumns)};
                harness.scene.settle();
                static_cast<void>(harness.frame());
                QQuickItem const& table = morph::qt_quick::testing::Scene::itemOf(mounted.root());
                REQUIRE(rowsHeld(table) == static_cast<int>(size));
                auto const began = Clock::now();
                rows.set(std::vector<AuthoredRow>(rows.get().begin() + static_cast<std::ptrdiff_t>(count),
                                                  rows.get().end()));
                harness.scene.settle();
                static_cast<void>(harness.frame());
                double const removed = millisSince(began);
                REQUIRE(rowsHeld(table) == static_cast<int>(size - count));
                if (run >= 0) {
                    samples.push_back(removed);
                }
            }
            return samples;
        };
        auto const ten = removal(10);
        auto const all = removal(size);
        std::println("| {} | {:.1f} | {:.1f} |", size, morph::bench::summarize(ten).median,
                     morph::bench::summarize(all).median);
        morph::bench::Case tenCase{kSuite, "R2 rows table below the threshold: ten rows removed"};
        tenCase.param("table", "authored").param("rows", static_cast<double>(size)).param("columns", 10);
        tenCase.time("frame", ten);
        morph::bench::Case allCase{kSuite, "R2 rows table below the threshold: every row removed"};
        allCase.param("table", "authored").param("rows", static_cast<double>(size)).param("columns", 10);
        allCase.time("frame", all);
    }
}
