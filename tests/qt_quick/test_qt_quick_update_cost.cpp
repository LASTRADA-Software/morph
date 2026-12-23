// SPDX-License-Identifier: Apache-2.0
//
// What a change costs on the real Qt Quick engine, as counts and never as times: the passes a container lays its
// children out in, the children its bindings read, the rows a table visits and the properties C++ writes. A case
// compares two sizes, so a cost that grows faster than the children fails at any machine's speed. Beside each count
// stand the cases that the deferred work is done by the frame that follows the change.

#include <QCoreApplication>
#include <QEvent>
#include <QImage>
#include <QJSValue>
#include <QLatin1Char>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointF>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRectF>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QVariantList>
#include <QtGlobal>
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <morph/reactive/signal.hpp>
#include <morph/ui/backend.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/view.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qt_quick/context.hpp"
#include "qt_quick/settler.hpp"
#include "qt_quick/widget.hpp"
#include "qt_quick_harness.hpp"

namespace ui = morph::ui;
namespace detail = morph::qt_quick::detail;
using morph::qt_quick::testing::Scene;

namespace {

/// One of the counts a component keeps in its `tally`, by name.
int tallyOf(QQuickItem const& item, QString const& name) {
    QVariant const tally = item.property("tally");
    REQUIRE(tally.isValid());
    QJSValue const count = tally.value<QJSValue>().property(name);
    REQUIRE(count.isNumber());
    return count.toInt();
}

/// A container and the texts in it.
template <class Container>
struct Filled {
    std::unique_ptr<Container> container;
    std::vector<std::unique_ptr<ui::TextWidget>> texts;
};

/// A grid of four columns over @p count texts, made as the mount makes them: each text is written after its adoption.
Filled<ui::GridWidget> makeGrid(Scene& scene, std::size_t count) {
    Filled<ui::GridWidget> made{.container = scene.backend().createGrid(nullptr), .texts = {}};
    made.container->setColumns(4);
    for (std::size_t child = 0; child < count; ++child) {
        made.texts.push_back(scene.backend().createText(made.container.get()));
        made.texts.back()->setLayout({.minWidth = 4});
        made.texts.back()->setText(std::format("item {}", child));
    }
    return made;
}

/// A column over @p count texts, of which every @p stretching-th stretches down; 0 for none.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): how many children, then which of them stretch.
Filled<ui::StackWidget> makeColumn(Scene& scene, std::size_t count, std::size_t stretching) {
    Filled<ui::StackWidget> made{.container = scene.backend().createStack(nullptr, ui::Axis::Vertical), .texts = {}};
    made.container->setLayout({.height = ui::Sizing::stretch()});
    for (std::size_t child = 0; child < count; ++child) {
        made.texts.push_back(scene.backend().createText(made.container.get()));
        made.texts.back()->setLayout(
            {.height = stretching != 0 && child % stretching == 0 ? ui::Sizing::stretch() : ui::Sizing{}});
        made.texts.back()->setText(std::format("item {}", child));
    }
    return made;
}

}  // namespace

// Mutation: call `place` where `schedulePlace` is asked (the passes are several for each cell).
TEST_CASE("qt_quick cost: a grid lays its cells out in as many passes however many it has", "[qt_quick][cost]") {
    auto const passesOf = [](std::size_t count) {
        Scene scene;
        auto const grid = makeGrid(scene, count);
        scene.settle();
        return Scene::itemOf(*grid.container).property("placePasses").toInt();
    };
    int const few = passesOf(50);
    int const many = passesOf(200);
    INFO("50 cells: " << few << " passes, 200 cells: " << many);
    CHECK(few > 0);
    CHECK(many <= few + 2);
    CHECK(many <= 8);
}

TEST_CASE("qt_quick cost: cells that all change in one turn are one change to their grid", "[qt_quick][cost]") {
    Scene scene;
    auto const grid = makeGrid(scene, 100);
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*grid.container);
    int const before = item.property("placePasses").toInt();
    for (auto const& text : grid.texts) {
        text->setText("another and a longer text");
    }
    scene.settle();
    int const passes = item.property("placePasses").toInt() - before;
    INFO(passes << " passes");
    CHECK(passes > 0);
    CHECK(passes <= 4);
}

// Mutation: find a child's share by walking the children in `MorphStack.shareOf`, or read the children as each is
// adopted (the visits grow with the square of the children, or faster).
TEST_CASE("qt_quick cost: a stack reads its children a number of times linear in them as it mounts",
          "[qt_quick][cost]") {
    auto const visitsOf = [](std::size_t count, std::size_t stretching) {
        Scene scene;
        auto const stack = makeColumn(scene, count, stretching);
        scene.settle();
        return tallyOf(Scene::itemOf(*stack.container), QStringLiteral("visits"));
    };
    for (std::size_t const stretching : {std::size_t{0}, std::size_t{50}, std::size_t{1}}) {
        int const few = visitsOf(50, stretching);
        int const many = visitsOf(200, stretching);
        INFO("every " << stretching << "th stretches; 50 children: " << few << " visits, 200: " << many);
        CHECK(few >= 50);
        CHECK(many <= 5 * few);
        CHECK(many <= 200 * 40);
    }
}

namespace {

/// Where each text of a container is, in the window.
std::vector<QRectF> placesOf(std::vector<std::unique_ptr<ui::TextWidget>> const& texts) {
    std::vector<QRectF> places;
    for (auto const& text : texts) {
        QQuickItem const& item = Scene::itemOf(*text);
        places.push_back(item.mapRectToScene(QRectF{0, 0, item.width(), item.height()}));
    }
    return places;
}

}  // namespace

// Mutation: leave `polish()` out of `Settler::ask` (the cells lie on one another until an event loop turn).
TEST_CASE("qt_quick cost: a frame drawn before the event loop turns shows every container settled",
          "[qt_quick][cost]") {
    Scene scene;
    // A wrapping row in a grid in a column with a share: each container's size follows the settled one inside it.
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setLayout({.height = ui::Sizing::stretch()});
    auto grid = scene.backend().createGrid(column.get());
    grid->setColumns(2);
    auto row = scene.backend().createStack(grid.get(), ui::Axis::Horizontal);
    row->setWrap(true);
    std::vector<std::unique_ptr<ui::TextWidget>> texts;
    auto const add = [&](ui::ContainerWidget* parent, std::string const& text, ui::LayoutHints const& hints) {
        texts.push_back(scene.backend().createText(parent));
        texts.back()->setLayout(hints);
        texts.back()->setText(text);
    };
    for (int word = 0; word < 40; ++word) {
        add(row.get(), std::format("word {}", word), {});
    }
    add(grid.get(), "beside", {});
    add(grid.get(), "below", {});
    add(column.get(), "stretches", {.height = ui::Sizing::stretch()});
    add(column.get(), "last", {});

    REQUIRE_FALSE(scene.window().grabWindow().isNull());
    std::vector<QRectF> const drawn = placesOf(texts);
    scene.settle();
    CHECK(drawn == placesOf(texts));

    // The same for a change of what is mounted: a child goes, one grows, and two change places.
    texts.erase(texts.begin());
    texts.front()->setText("a much longer text than the word it was");
    column->moveChild(*texts.back(), 0);
    grid->moveChild(*texts.at(texts.size() - 3), 0);
    REQUIRE_FALSE(scene.window().grabWindow().isNull());
    std::vector<QRectF> const changed = placesOf(texts);
    CHECK(changed != drawn);
    scene.settle();
    CHECK(changed == placesOf(texts));
    CHECK(changed.back().top() < changed.front().top());
    CHECK(changed.at(changed.size() - 3).left() < changed.front().left());
}

// Mutation: leave `settleNow` out of `ItemBase::takeFocus` (the field is at the grid's top when it takes the focus, so
// the scroll stays where it is).
TEST_CASE("qt_quick cost: a field focused in the turn that mounts it is scrolled into view", "[qt_quick][cost]") {
    Scene scene;
    auto scroll = scene.backend().createScroll(nullptr, ui::Axis::Vertical);
    scroll->setLayout({.height = ui::Sizing::fixed(6)});
    auto grid = scene.backend().createGrid(scroll.get());
    grid->setColumns(1);
    scene.settle();
    std::vector<std::unique_ptr<ui::TextInputWidget>> inputs;
    inputs.reserve(20);
    for (int field = 0; field < 20; ++field) {
        inputs.push_back(scene.backend().createTextInput(grid.get(), {}));
    }
    inputs.back()->focus();
    scene.settle();
    QQuickItem const& viewport = Scene::itemOf(*scroll);
    QQuickItem const& field = Scene::itemOf(*inputs.back());
    qreal const bottom = field.mapToItem(&viewport, QPointF{0, field.height()}).y();
    CHECK(bottom <= viewport.height() + 1.0);
    CHECK(bottom > 0);
}

// Mutation: hold the bare item in what `Settler::ask` keeps (the settle reads a deleted item).
TEST_CASE("qt_quick cost: a container destroyed with its settle pending is not settled", "[qt_quick][cost]") {
    Scene scene;
    auto outer = scene.backend().createGrid(nullptr);
    outer->setColumns(2);
    auto kept = scene.backend().createText(outer.get());
    kept->setText("kept");
    for (int round = 0; round < 3; ++round) {
        auto grid = makeGrid(scene, 8);
        auto stack = makeColumn(scene, 8, 1);
        auto inner = scene.backend().createGrid(outer.get());
        auto text = scene.backend().createText(inner.get());
        text->setText("going");
        // The children first in one container and the container first in the other, before the event loop turns.
        grid.texts.clear();
        grid.container.reset();
        stack.container.reset();
        stack.texts.clear();
        text.reset();
        inner.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
    }
    scene.settle();
    CHECK(Scene::itemOf(*kept).height() > 0);
    CHECK(Scene::itemOf(*outer).implicitHeight() == Catch::Approx(Scene::itemOf(*kept).implicitHeight()).margin(1.0));
}

// Mutation: leave `Qt.callLater` out of `settleLater` (a container without C++ behind it never lays its children out).
TEST_CASE("qt_quick cost: a container a host's component declares lays out without the settler", "[qt_quick][cost]") {
    Scene scene;
    QQmlComponent component{&scene.engine()};
    component.setData(R"(
        import QtQuick
        import MorphUi
        Item {
            id: root
            width: 400; height: 400
            property Component extra: Component { MorphText { text: "added" } }
            MorphGrid { id: grid; objectName: "grid"; width: 400; columns: 2 }
            MorphStack { id: stack; objectName: "stack"; width: 400; height: 300; y: 100 }
            function fill() {
                for (let i = 0; i < 4; ++i)
                    extra.createObject(grid.content)
                for (let i = 0; i < 2; ++i)
                    extra.createObject(stack.content, {"heightKind": 2, "heightAmount": 1})
            }
        })",
                      QUrl{});
    std::unique_ptr<QObject> const made{component.create()};
    auto* const root = qobject_cast<QQuickItem*>(made.get());
    INFO(component.errorString().toStdString());
    REQUIRE(root != nullptr);
    root->setParentItem(scene.window().contentItem());
    REQUIRE(QMetaObject::invokeMethod(root, "fill"));
    scene.settle();
    auto const childrenOf = [&](char const* name) {
        auto* const container = root->findChild<QQuickItem*>(QString::fromLatin1(name));
        REQUIRE(container != nullptr);
        return container->property("content").value<QQuickItem*>()->childItems();
    };
    QList<QQuickItem*> const cells = childrenOf("grid");
    REQUIRE(cells.size() == 4);
    CHECK(cells.at(1)->x() == Catch::Approx(200).margin(1.0));
    CHECK(cells.at(2)->y() > 0);
    QList<QQuickItem*> const sharing = childrenOf("stack");
    REQUIRE(sharing.size() == 2);
    CHECK(sharing.at(0)->height() == Catch::Approx(150).margin(1.0));
    CHECK(sharing.at(1)->height() == Catch::Approx(150).margin(1.0));
    root->setParentItem(nullptr);
}

// Mutation: leave the row of a horizontal scroll out of the settler's watch (the first frame has the children at their
// natural widths).
TEST_CASE("qt_quick cost: a horizontal scroll's children share the viewport's width in the first frame",
          "[qt_quick][cost]") {
    Scene scene;
    auto scroll = scene.backend().createScroll(nullptr, ui::Axis::Horizontal);
    scroll->setLayout({.width = ui::Sizing::stretch()});
    auto first = scene.backend().createText(scroll.get());
    first->setText("a");
    first->setLayout({.width = ui::Sizing::stretch()});
    auto second = scene.backend().createText(scroll.get());
    second->setText("longer");
    second->setLayout({.width = ui::Sizing::stretch()});
    REQUIRE_FALSE(scene.window().grabWindow().isNull());
    qreal const width = Scene::itemOf(*scroll).width();
    CHECK(Scene::itemOf(*first).width() == Catch::Approx(width / 2).margin(1.0));
    CHECK(Scene::itemOf(*second).width() == Catch::Approx(width / 2).margin(1.0));
}

// Mutation: run the stages until none is asked in `Settler::settleNow` (the frame never ends), or leave the post out
// after a cut-off run (the rest never runs).
TEST_CASE("qt_quick cost: a container that never settles does not hold a frame", "[qt_quick][cost]") {
    Scene scene;
    detail::Settler settler{scene.window().contentItem()};
    QObject owner;
    int runs = 0;
    bool again = true;
    std::function<void()> const ask = [&] {
        settler.ask(owner, detail::Settler::Stage::Layouts, [&] {
            ++runs;
            if (again) {
                ask();
            }
        });
    };
    ask();
    CHECK(runs == 0);
    REQUIRE_FALSE(scene.window().grabWindow().isNull());
    int const inFrame = runs;
    CHECK(inFrame > 1);
    CHECK(inFrame <= 1'000);
    QCoreApplication::sendPostedEvents(&settler, QEvent::User);
    CHECK(runs > inFrame);
    again = false;
    scene.settle();
    int const settled = runs;
    scene.settle();
    CHECK(runs == settled);
}

// Mutation: let a throw leave `Settler::runStage`, or run the work of an owner that is gone.
TEST_CASE("qt_quick cost: the settler contains a throw and runs nothing for an owner that is gone",
          "[qt_quick][cost]") {
    Scene const scene;
    detail::Settler settler{nullptr};
    std::vector<std::string> ran;
    auto const asks = [&](QObject& owner, detail::Settler::Stage stage, std::string const& name) {
        settler.ask(owner, stage, [&ran, name = std::string{name}] { ran.push_back(name); });
    };
    QObject throwing;
    QObject throwingOther;
    QObject layout;
    QObject table;
    QObject forgotten;
    settler.ask(throwing, detail::Settler::Stage::Tables, [] { throw std::runtime_error{"no layout"}; });
    // NOLINTNEXTLINE(hicpp-exception-baseclass): a throw of any type is what this holds.
    settler.ask(throwingOther, detail::Settler::Stage::Tables, [] { throw 1; });
    asks(layout, detail::Settler::Stage::Layouts, "layout");
    asks(layout, detail::Settler::Stage::Layouts, "layout again");
    asks(table, detail::Settler::Stage::Tables, "table");
    asks(forgotten, detail::Settler::Stage::Tables, "forgotten");
    settler.forget(forgotten);
    {
        QObject gone;
        asks(gone, detail::Settler::Stage::Tables, "gone");
    }
    settler.settleNow();
    CHECK(ran == std::vector<std::string>{"table", "layout"});
    // A throw leaves the settler able to run what is asked next.
    asks(layout, detail::Settler::Stage::Layouts, "later");
    settler.settleNow();
    CHECK(ran.back() == "later");
}

namespace {

/// A table below the virtualization threshold, its rows and their cells.
struct SmallTable {
    std::unique_ptr<ui::TableWidget> table;
    std::vector<std::unique_ptr<ui::StackWidget>> rows;
    std::vector<std::unique_ptr<ui::TextWidget>> cells;
};

constexpr std::size_t kTableColumns = 4;

/// A table of @p count rows of four texts, made as the mount makes them. The texts' widths fall and rise over the
/// rows, so cells both widen their columns and stay narrower than them.
SmallTable makeRows(Scene& scene, std::size_t count) {
    SmallTable made{.table = scene.backend().createTable(nullptr), .rows = {}, .cells = {}};
    made.table->setColumns({{.label = "A", .width = ui::Sizing::content()},
                            {.label = "B", .width = ui::Sizing::content()},
                            {.label = "C"},
                            {.label = "D"}});
    made.table->setSelectionMode(ui::SelectionMode::Multiple);
    made.table->setSelectColumn(true);
    for (std::size_t row = 0; row < count; ++row) {
        made.rows.push_back(scene.backend().createStack(made.table.get(), ui::Axis::Horizontal));
        made.table->setRowKey(*made.rows.back(), ui::Key{static_cast<std::int64_t>(row)});
        for (std::size_t column = 0; column < kTableColumns; ++column) {
            made.cells.push_back(scene.backend().createText(made.rows.back().get()));
            made.cells.back()->setText(std::string(1 + ((row * 7) % 13), 'x'));
        }
    }
    return made;
}

/// What a table's change costs: the properties C++ wrote, the rows the table read, and the passes its rows placed
/// their cells in, all together.
struct TableCost {
    std::size_t writes = 0;
    int rowsRead = 0;
    int passes = 0;
};

TableCost costOf(SmallTable const& table) {
    detail::ItemBase const* const base = detail::baseOf(*table.table);
    REQUIRE(base != nullptr);
    QQuickItem const& item = Scene::itemOf(*table.table);
    TableCost cost{.writes = base->context().counts().writes,
                   .rowsRead = item.property("rowScans").toInt() + item.property("rowCounts").toInt(),
                   .passes = 0};
    for (auto const& row : table.rows) {
        cost.passes += Scene::itemOf(*row).property("placePasses").toInt();
    }
    return cost;
}

TableCost operator-(TableCost const& after, TableCost const& before) {
    return {.writes = after.writes - before.writes,
            .rowsRead = after.rowsRead - before.rowsRead,
            .passes = after.passes - before.passes};
}

std::string textOf(TableCost const& cost) {
    return std::format("{} writes, {} rows read, {} passes", cost.writes, cost.rowsRead, cost.passes);
}

/// Whether @p many, the cost over four times the rows, is at most five times @p few, each count with a small floor.
void checkLinear(char const* change, TableCost const& few, TableCost const& many) {
    INFO(change << ": 50 rows: " << textOf(few) << "; 200 rows: " << textOf(many));
    CHECK(many.writes <= (5 * few.writes) + 50);
    CHECK(many.rowsRead <= (5 * few.rowsRead) + 50);
    CHECK(many.passes <= (5 * few.passes) + 50);
}

/// The costs of one table: its mount, its rows reversed, every row selected, and all but one row destroyed.
struct TableCosts {
    TableCost mount;
    TableCost reversed;
    TableCost selected;
    TableCost removed;
};

TableCosts costsFor(std::size_t count) {
    Scene scene;
    TableCosts costs;
    SmallTable table = makeRows(scene, count);
    scene.settle();
    costs.mount = costOf(table);

    TableCost before = costOf(table);
    for (std::size_t row = 1; row < count; ++row) {
        table.table->moveChild(*table.rows.at(row), 0);
    }
    scene.settle();
    costs.reversed = costOf(table) - before;

    std::vector<ui::Key> keys;
    keys.reserve(count);
    for (std::size_t row = 0; row < count; ++row) {
        keys.emplace_back(static_cast<std::int64_t>(row));
    }
    before = costOf(table);
    table.table->setSelection(keys);
    scene.settle();
    costs.selected = costOf(table) - before;

    before = costOf(table);
    while (table.rows.size() > 1) {
        before.passes -= Scene::itemOf(*table.rows.back()).property("placePasses").toInt();
        table.cells.resize(table.cells.size() - kTableColumns);
        table.rows.pop_back();
    }
    scene.settle();
    costs.removed = costOf(table) - before;
    return costs;
}

}  // namespace

// Mutation: stripe the rows in `TableImpl::adopted` (the writes of a mount grow with the square of the rows), rescan a
// column for each cell that reports (the rows read do), or place a row for each of its cells (the passes do).
TEST_CASE("qt_quick cost: a table's mount, reorder, selection and removal are linear in its rows",
          "[qt_quick][cost][table]") {
    TableCosts const few = costsFor(50);
    TableCosts const many = costsFor(200);
    CHECK(few.mount.passes >= 50);
    CHECK(few.mount.rowsRead > 0);
    checkLinear("mount", few.mount, many.mount);
    checkLinear("reversed", few.reversed, many.reversed);
    checkLinear("selected", few.selected, many.selected);
    checkLinear("removed", few.removed, many.removed);
    // A row places its cells a fixed number of times, whatever the cells report as they are written.
    CHECK(many.mount.passes <= 200 * 4);
}

// Mutation: write a row's whole map for each of its marked cells.
TEST_CASE("qt_quick cost: a row's marks, accents and load states are one write of each", "[qt_quick][cost][table]") {
    Scene scene;
    SmallTable const table = makeRows(scene, 2);
    scene.settle();
    TableCost const before = costOf(table);
    for (std::size_t column = 0; column < kTableColumns; ++column) {
        table.table->setCellMarks(*table.rows.at(0), column, {.modified = true});
        table.table->setCellAccent(*table.rows.at(0), column, {.tone = ui::Tone::Warn});
        table.table->setCellLoad(*table.rows.at(0), column, ui::CellLoad::Failed);
    }
    scene.settle();
    TableCost const cost = costOf(table) - before;
    INFO(textOf(cost));
    CHECK(cost.writes == 3);
    for (char const* const map : {"cellMarks", "cellAccents", "cellLoads"}) {
        INFO(map);
        CHECK(Scene::itemOf(*table.rows.at(0)).property(map).toMap().size() == 4);
    }
}

// Mutation: leave the implicit height's connection out of `placeOnChange` or `TableRowImpl::adopted` (the cell keeps
// the height of the one line it had before it was given its width).
TEST_CASE("qt_quick cost: runs written before their container first settles wrap in the width it gives them",
          "[qt_quick][cost]") {
    std::vector<ui::TextSpan> const spans{{.text = "99.4"}, {.text = " % of the limit", .strong = true}};
    Scene scene;
    auto grid = scene.backend().createGrid(nullptr);
    grid->setLayout({.width = ui::Sizing::fixed(16)});
    grid->setColumns(2);
    auto inGrid = scene.backend().createText(grid.get());
    inGrid->setSpans(spans);
    auto row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    row->setLayout({.width = ui::Sizing::fixed(8)});
    row->setWrap(true);
    auto inRow = scene.backend().createText(row.get());
    inRow->setSpans(spans);
    auto table = scene.backend().createTable(nullptr);
    table->setColumns({{.label = "A", .width = ui::Sizing::fixed(8)}});
    auto tableRow = scene.backend().createStack(table.get(), ui::Axis::Horizontal);
    auto inTable = scene.backend().createText(tableRow.get());
    inTable->setSpans(spans);
    scene.settle();
    for (auto const* const text : {inGrid.get(), inRow.get(), inTable.get()}) {
        QQuickItem const& item = Scene::itemOf(*text);
        QQuickItem const& label = Scene::controlOf(*text);
        INFO("width " << item.width() << ", height " << item.height() << ", label " << label.width() << " by "
                      << label.height() << ", content height " << label.property("contentHeight").toReal());
        CHECK(label.property("contentHeight").toReal() >
              1.5 * scene.engine()
                        .singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"))
                        ->property("unitHeight")
                        .toReal());
        CHECK(item.height() >= label.property("contentHeight").toReal() - 1.0);
    }
}

namespace {

/// What a table shows of its rows: each cell's place in the table, each row's stripe and selection, and the counts.
std::string shownBy(SmallTable const& table) {
    QQuickItem const& item = Scene::itemOf(*table.table);
    std::string shown = std::format("{} of {} selected\n", item.property("selectedShown").toInt(),
                                    item.property("shownCount").toInt());
    for (auto const& row : table.rows) {
        QQuickItem const& rowItem = Scene::itemOf(*row);
        if (!rowItem.isVisible()) {
            shown += "hidden\n";
            continue;
        }
        shown += std::format("{} {}:", rowItem.property("alternate").toBool() ? "odd" : "even",
                             rowItem.property("selected").toBool() ? "selected" : "not selected");
        for (QQuickItem const* const cell : rowItem.property("content").value<QQuickItem*>()->childItems()) {
            QRectF const place = cell->mapRectToItem(&item, QRectF{0, 0, cell->width(), cell->height()});
            shown += std::format(" {:.1f},{:.1f} {:.1f}x{:.1f}", place.x(), place.y(), place.width(), place.height());
        }
        shown += '\n';
    }
    return shown;
}

/// Several changes of a mounted table of eight rows, with no turn of the event loop between them.
void changeRows(Scene& scene, SmallTable& table) {
    // The widest cell goes with its row, one cell shrinks, another grows, a row is added and comes first.
    table.cells.erase(table.cells.begin(), table.cells.begin() + kTableColumns);
    table.rows.erase(table.rows.begin());
    table.cells.at(1)->setText("y");
    table.cells.at(kTableColumns + 2)->setText("a text that is longer than any");
    table.rows.push_back(scene.backend().createStack(table.table.get(), ui::Axis::Horizontal));
    table.table->setRowKey(*table.rows.back(), ui::Key{std::int64_t{100}});
    for (std::size_t column = 0; column < kTableColumns; ++column) {
        table.cells.push_back(scene.backend().createText(table.rows.back().get()));
        table.cells.back()->setText("new");
    }
    table.table->moveChild(*table.rows.back(), 0);
    std::ranges::rotate(table.rows, std::prev(table.rows.end()));
    table.rows.at(2)->setVisible(false);
    table.table->setSelection({ui::Key{std::int64_t{100}}, ui::Key{std::int64_t{2}}, ui::Key{std::int64_t{3}}});
}

}  // namespace

// Mutation: raise the column for a cell that shrank in `MorphTable.settleColumns` instead of rescanning it, or leave
// the rows' settle to the event loop alone (`Settler::ask` without `polish`).
TEST_CASE("qt_quick cost: a table's next frame shows every change of its rows", "[qt_quick][cost][table]") {
    Scene scene;
    SmallTable table = makeRows(scene, 8);
    table.cells.front()->setText("the widest text of the first column");
    REQUIRE_FALSE(scene.window().grabWindow().isNull());
    std::string const mounted = shownBy(table);
    scene.settle();
    CHECK(mounted == shownBy(table));

    changeRows(scene, table);
    REQUIRE_FALSE(scene.window().grabWindow().isNull());
    std::string const changed = shownBy(table);
    scene.settle();
    CHECK(changed == shownBy(table));
    QQuickItem const& item = Scene::itemOf(*table.table);
    CHECK(item.property("shownCount").toInt() == 7);
    CHECK(item.property("selectedShown").toInt() == 2);
    CHECK_FALSE(Scene::itemOf(*table.rows.at(0)).property("alternate").toBool());
    CHECK(Scene::itemOf(*table.rows.at(1)).property("alternate").toBool());

    // The same rows mounted afresh are laid out the same: the widths are those of the rows there are.
    Scene again;
    SmallTable fresh = makeRows(again, 8);
    for (std::size_t row = 0; row < fresh.rows.size(); ++row) {
        fresh.table->setRowKey(*fresh.rows.at(row),
                               ui::Key{row == 0 ? std::int64_t{100} : static_cast<std::int64_t>(row)});
        auto const* const cells = Scene::itemOf(*table.rows.at(row)).property("content").value<QQuickItem*>();
        for (std::size_t column = 0; column < kTableColumns; ++column) {
            fresh.cells.at((row * kTableColumns) + column)
                ->setText(
                    cells->childItems().at(static_cast<qsizetype>(column))->property("text").toString().toStdString());
        }
    }
    fresh.rows.at(2)->setVisible(false);
    fresh.table->setSelection({ui::Key{std::int64_t{100}}, ui::Key{std::int64_t{2}}, ui::Key{std::int64_t{3}}});
    again.settle();
    CHECK(changed == shownBy(fresh));
}

// Each change alone, since one that asks for a settle hides that another does not.
// Mutation: leave `rowsChanged` out of `TableImpl::moved` (the stripes keep the old order), `recount` out of the row's
// `onVisibleChanged` or `onSelectedChanged`, or the connection to `columnStale` out of `TableRowImpl::adopted`.
TEST_CASE("qt_quick cost: each change of a table's rows settles by the next frame", "[qt_quick][cost][table]") {
    Scene scene;
    SmallTable table = makeRows(scene, 4);
    table.cells.at(kTableColumns)->setText("the widest text of the first column");
    table.table->setSelection({ui::Key{std::int64_t{1}}});
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*table.table);
    auto const firstWidth = [&item] { return item.property("widths").toList().at(0).toReal(); };
    auto const alternates = [&table] {
        std::vector<bool> stripes;
        stripes.reserve(table.rows.size());
        for (auto const& row : table.rows) {
            stripes.push_back(Scene::itemOf(*row).property("alternate").toBool());
        }
        return stripes;
    };
    qreal const wide = firstWidth();
    REQUIRE(alternates() == std::vector<bool>{false, true, false, true});
    REQUIRE(item.property("shownCount").toInt() == 4);
    REQUIRE(item.property("selectedShown").toInt() == 1);

    SECTION("a row moved") {
        table.table->moveChild(*table.rows.at(3), 0);
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(alternates() == std::vector<bool>{true, false, true, false});
        CHECK(firstWidth() == wide);
    }
    SECTION("the row with the widest cell removed") {
        table.cells.erase(table.cells.begin() + kTableColumns, table.cells.begin() + (2 * kTableColumns));
        table.rows.erase(std::next(table.rows.begin()));
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(firstWidth() < wide);
        CHECK(alternates() == std::vector<bool>{false, true, false});
        CHECK(item.property("shownCount").toInt() == 3);
        CHECK(item.property("selectedShown").toInt() == 0);
    }
    SECTION("that row hidden and shown") {
        table.rows.at(1)->setVisible(false);
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(firstWidth() < wide);
        CHECK(item.property("shownCount").toInt() == 3);
        CHECK(item.property("selectedShown").toInt() == 0);
        table.rows.at(1)->setVisible(true);
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(firstWidth() == wide);
        CHECK(item.property("selectedShown").toInt() == 1);
    }
    SECTION("the widest cell hidden, and one shrunk") {
        table.cells.at(kTableColumns)->setVisible(false);
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(firstWidth() < wide);
        table.cells.at(kTableColumns)->setVisible(true);
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(firstWidth() == wide);
        table.cells.at(kTableColumns)->setText("short");
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(firstWidth() < wide);
    }
    SECTION("a row selected") {
        table.table->setSelection({ui::Key{std::int64_t{1}}, ui::Key{std::int64_t{2}}});
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(item.property("selectedShown").toInt() == 2);
    }
    SECTION("other columns") {
        table.table->setColumns({{.label = "A", .width = ui::Sizing::fixed(4)},
                                 {.label = "B", .width = ui::Sizing::content()},
                                 {.label = "C", .width = ui::Sizing::content()},
                                 {.label = "D", .width = ui::Sizing::content()}});
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        CHECK(firstWidth() < wide);
        QVariantList const widths = item.property("widths").toList();
        REQUIRE(widths.size() == 4);
        for (std::size_t column = 1; column < kTableColumns; ++column) {
            CHECK(widths.at(static_cast<qsizetype>(column)).toReal() >=
                  Scene::itemOf(*table.cells.at(column)).implicitWidth());
        }
        QQuickItem const& last = Scene::itemOf(*table.cells.at(3));
        CHECK(last.x() >= widths.at(0).toReal() + widths.at(1).toReal() + widths.at(2).toReal());
    }
}

// Mutation: leave `forget` out of `~ItemBase` (the settle calls the widget that is gone).
TEST_CASE("qt_quick cost: a table or a row destroyed with its settle pending is not settled",
          "[qt_quick][cost][table]") {
    Scene scene;
    for (bool const tableFirst : {false, true}) {
        SmallTable table = makeRows(scene, 3);
        table.table->setCellMarks(*table.rows.at(1), 0, {.modified = true});
        if (tableFirst) {
            table.table.reset();
        }
        table.cells.clear();
        table.rows.clear();
        table.table.reset();
        // The items are alive until the event loop turns, and the widgets are not.
        REQUIRE_FALSE(scene.window().grabWindow().isNull());
        scene.settle();
    }
    SmallTable table = makeRows(scene, 3);
    scene.settle();
    table.table->setCellMarks(*table.rows.at(1), 0, {.modified = true});
    table.cells.erase(table.cells.begin() + kTableColumns, table.cells.begin() + (2 * kTableColumns));
    table.rows.erase(std::next(table.rows.begin()));
    REQUIRE_FALSE(scene.window().grabWindow().isNull());
    CHECK(Scene::itemOf(*table.table).property("shownCount").toInt() == 2);
}

// Mutation: mark a row by its key alone in `TableImpl::mark` (a heading row with a requested key is selected), or
// leave the mark out of `setRowHeading`.
TEST_CASE("qt_quick cost: a row told its key or its kind after the selection is marked by it",
          "[qt_quick][cost][table]") {
    Scene scene;
    SmallTable const table = makeRows(scene, 3);
    table.table->setSelection({ui::Key{std::int64_t{0}}, ui::Key{std::int64_t{1}}, ui::Key{std::int64_t{9}}});
    auto const selected = [&table] {
        std::vector<bool> marks;
        marks.reserve(table.rows.size());
        for (auto const& row : table.rows) {
            marks.push_back(Scene::itemOf(*row).property("selected").toBool());
        }
        return marks;
    };
    // At once, without a settle: a selection is state and no layout.
    CHECK(selected() == std::vector<bool>{true, true, false});
    table.table->setRowKey(*table.rows.at(2), ui::Key{std::int64_t{9}});
    table.table->setRowHeading(*table.rows.at(0));
    CHECK(selected() == std::vector<bool>{false, true, true});
    table.table->setSelectionView({ui::Key{std::int64_t{9}}});
    CHECK(selected() == std::vector<bool>{false, true, false});
    table.table->setRowSummary(*table.rows.at(1));
    CHECK(selected() == std::vector<bool>{false, false, false});
    scene.settle();
    CHECK(Scene::itemOf(*table.table).property("shownCount").toInt() == 1);
}

namespace {

struct NumberedRow {
    std::int64_t id = 0;
    bool operator==(NumberedRow const&) const = default;
};

/// A table over rows the author's code gives, above its virtualization threshold, so it measures the rows it realizes.
ui::Node authoredTable(std::size_t count) {
    std::vector<NumberedRow> rows;
    rows.reserve(count);
    for (std::size_t row = 0; row < count; ++row) {
        rows.push_back({.id = static_cast<std::int64_t>(row)});
    }
    return ui::table<NumberedRow>(
        {{.label = "Id"}}, [rows = std::move(rows)] { return rows; },
        [](NumberedRow const& row) { return ui::Key{row.id}; },
        [](morph::reactive::Signal<NumberedRow> const& row) {
            return std::vector<ui::Node>{ui::text({.text = [&row] {
                // Every third row is two lines tall, so a row's height is not the mean of the heights.
                return std::to_string(row.get().id) + (row.get().id % 3 == 0 ? "\nsecond line" : "");
            }})};
        },
        {.virtualize = {.threshold = 5, .overscan = 2}, .common = {.layout = {.height = ui::Sizing::stretch()}}});
}

QQuickItem& flickOf(QQuickItem const& table) {
    auto* const flick = table.findChild<QQuickItem*>(QStringLiteral("flick"));
    REQUIRE(flick != nullptr);
    return *flick;
}

/// Scrolls the table from its top to its bottom, so it has measured every row.
void scrollThrough(Scene& scene, QQuickItem& flick) {
    qreal at = 0;
    while (at < flick.property("contentHeight").toReal() - flick.height()) {
        at += flick.height() * 0.8;
        flick.setProperty("contentY", std::min(at, flick.property("contentHeight").toReal() - flick.height()));
        scene.settle();
    }
}

int measuredIn(QQuickItem const& table) {
    return table.property("measuredIndices").value<QJSValue>().property(QStringLiteral("length")).toInt();
}

}  // namespace

// Mutation: sum the measured rows one by one in `heightBefore`.
TEST_CASE("qt_quick cost: a scroll step does not read every height measured", "[qt_quick][cost][table]") {
    Scene scene;
    ui::Mounted const mounted{scene.runtime(), scene.backend(), authoredTable(400)};
    scene.settle();
    QQuickItem const& table = Scene::itemOf(mounted.root());
    QQuickItem& flick = flickOf(table);
    auto const stepCost = [&](qreal position) {
        int const before = tallyOf(table, QStringLiteral("heights"));
        flick.setProperty("contentY", position);
        scene.settle();
        return tallyOf(table, QStringLiteral("heights")) - before;
    };
    int const first = stepCost(200);
    scrollThrough(scene, flick);
    REQUIRE(measuredIn(table) == 400);
    int const last = stepCost(flick.property("contentY").toReal() - 200);
    INFO("with few rows measured: " << first << " heights read, with all 400: " << last);
    CHECK(first > 0);
    // A position is found in as many reads as the tree of heights is deep, which the logarithm of the rows bounds.
    CHECK(last <= 4 * first);
}

// Mutation: drop the copied total of a doubled tree in `addHeight`, or the height's change of a row measured again.
TEST_CASE("qt_quick cost: a table finds its rows' positions as a sum over every row does", "[qt_quick][cost][table]") {
    Scene scene;
    ui::Mounted const mounted{scene.runtime(), scene.backend(), authoredTable(90)};
    scene.settle();
    QQuickItem& table = Scene::itemOf(mounted.root());
    QQuickItem& flick = flickOf(table);
    auto const check = [&table](char const* when) {
        INFO(when << ", " << measuredIn(table) << " rows measured");
        constexpr int kTotal = 90;
        REQUIRE(table.property("totalRows").toInt() == kTotal);
        qreal const estimate = table.property("estimatedRowHeight").toReal();
        auto const measured = table.property("measured").value<QJSValue>();
        std::vector<qreal> tops{0};
        for (quint32 row = 0; row < kTotal; ++row) {
            QJSValue const height = measured.property(row);
            tops.push_back(tops.back() + (height.isNumber() ? height.toNumber() : estimate));
        }
        for (int count = 0; count <= kTotal; ++count) {
            qreal before = -1;
            REQUIRE(
                QMetaObject::invokeMethod(&table, "heightBefore", Q_RETURN_ARG(double, before), Q_ARG(int, count)));
            CHECK(before == Catch::Approx(tops.at(static_cast<std::size_t>(count))));
        }
        // The middle of every row, one past the end, and above the start.
        auto const rowAt = [&table](qreal position) {
            QVariant found;
            REQUIRE(
                QMetaObject::invokeMethod(&table, "rowAt", Q_RETURN_ARG(QVariant, found), Q_ARG(double, position)));
            return found.value<QJSValue>().property(QStringLiteral("index")).toInt();
        };
        for (int row = 0; row < kTotal; ++row) {
            CHECK(rowAt((tops.at(static_cast<std::size_t>(row)) + tops.at(static_cast<std::size_t>(row) + 1)) / 2) ==
                  row);
        }
        CHECK(rowAt(tops.back() + 1'000) == kTotal - 1);
        CHECK(rowAt(-5) == 0);
    };
    check("at first");
    // A jump measures rows far from those measured before.
    flick.setProperty("contentY", flick.property("contentHeight").toReal() / 2);
    scene.settle();
    check("after a jump");
    scrollThrough(scene, flick);
    REQUIRE(measuredIn(table) == 90);
    check("with every row measured");
    // Rows measured again take their new heights.
    scene.engine()
        .singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"))
        ->setProperty("tableCellPaddingY", 20);
    scene.settle();
    check("after the padding changed");
}

// Mutation: report a last row too early by more than the overscan in `reportVisibleRange`, or return from the mount's
// `applyWindow` before it puts the realized rows in order.
TEST_CASE("qt_quick cost: a scrolled table realizes every row its viewport shows", "[qt_quick][cost][table]") {
    Scene scene;
    ui::Mounted const mounted{scene.runtime(), scene.backend(), authoredTable(90)};
    scene.settle();
    QQuickItem const& table = Scene::itemOf(mounted.root());
    QQuickItem& flick = flickOf(table);
    qreal const end = flick.property("contentHeight").toReal() - flick.height();
    // Jumps that replace every realized row, and steps up and down that keep some.
    for (qreal const part : {0.0, 0.31, 0.77, 1.0, 0.5, 0.4, 0.3, 0.4, 0.02}) {
        flick.setProperty("contentY", end * part);
        scene.settle();
        auto const* const body = table.property("content").value<QQuickItem*>();
        qreal const top = flick.property("contentY").toReal();
        INFO("at " << part << ", from " << top);
        CHECK(body->y() <= top);
        CHECK(body->y() + body->height() >= top + flick.height() - 0.5);
        CHECK(table.property("realizedCount").toInt() < 90);
        // The rows stand in view order from the first realized, whichever way the table was scrolled.
        int expected = table.property("realizedFirst").toInt();
        for (QQuickItem const* const row : body->childItems()) {
            auto const* const cells = row->property("content").value<QQuickItem*>();
            if (cells == nullptr || cells->childItems().isEmpty()) {
                continue;
            }
            CHECK(cells->childItems().first()->property("text").toString().section(QLatin1Char('\n'), 0, 0).toInt() ==
                  expected);
            ++expected;
        }
        CHECK(expected - table.property("realizedFirst").toInt() == table.property("realizedCount").toInt());
    }
}

namespace {

/// An item that counts the calls to its meta-object: Qt finds a property by name through `metaObject()` each time,
/// in `indexOfProperty`, `property` and `setProperty` alike, so the count is the number of searches by name.
class LookupCountingItem final : public QQuickItem {
public:
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-virtual-functions,modernize-use-override): Q_OBJECT declares it
    [[nodiscard]] QMetaObject const* metaObject() const override {
        ++lookups;
        return QQuickItem::metaObject();
    }

    mutable int lookups = 0;
};

}  // namespace

// Mutation: read or write the property by its name in `ItemBase::write` (each is a second search).
TEST_CASE("qt_quick cost: a property write finds the property by name once", "[qt_quick][cost]") {
    Scene scene;
    auto const anchor = scene.backend().createText(nullptr);
    detail::Context& context = detail::baseOf(*anchor)->context();
    auto* const item = new LookupCountingItem;  // NOLINT(cppcoreguidelines-owning-memory): the widget deletes it
    detail::ItemBase const widget{context, {.item = item, .relay = new detail::Relay{item}}, nullptr};
    std::size_t const writesBefore = context.counts().writes;

    item->lookups = 0;
    widget.write("z", 3.0);
    CHECK(item->z() == 3.0);
    CHECK(item->lookups == 1);
    CHECK(context.counts().writes == writesBefore + 1);

    // A value the item already holds is read and not written.
    item->lookups = 0;
    widget.write("z", 3.0);
    CHECK(item->lookups == 1);
    CHECK(context.counts().writes == writesBefore + 1);

    item->lookups = 0;
    widget.offer("z", 5.0);
    CHECK(item->z() == 5.0);
    CHECK(item->lookups == 1);
    CHECK(context.counts().writes == writesBefore + 2);

    // A name the item does not declare costs the one search, is not written, and is not made a dynamic property.
    item->lookups = 0;
    widget.offer("fillsWidth", true);
    CHECK(item->lookups == 1);
    CHECK(item->dynamicPropertyNames().isEmpty());
    CHECK(context.counts().writes == writesBefore + 2);

    // A property the item declares read-only keeps its value, and is not made a dynamic property either.
    QRectF const shape = item->childrenRect();
    widget.write("childrenRect", QRectF{1, 2, 3, 4});
    CHECK(item->childrenRect() == shape);
    CHECK(item->dynamicPropertyNames().isEmpty());
}
