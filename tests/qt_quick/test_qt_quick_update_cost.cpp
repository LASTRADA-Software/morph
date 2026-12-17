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
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/view.hpp>
#include <stdexcept>
#include <string>
#include <vector>

#include "qt_quick/settler.hpp"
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
    QObject layout;
    QObject table;
    QObject forgotten;
    settler.ask(throwing, detail::Settler::Stage::Tables, [] { throw std::runtime_error{"no layout"}; });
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
}
