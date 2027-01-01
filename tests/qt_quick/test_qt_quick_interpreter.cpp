// SPDX-License-Identifier: Apache-2.0
//
// UI documents mounted by the interpreter on the Qt Quick backend and driven through the real engine (spec 3 §11):
// a bound property follows its value, a flush is one frame, a refused selection snaps back, typing keeps the cursor,
// a dialog dismisses and reopens; lists reconcile with the fewest moves, keep focus across a reorder and carry an
// int64 key above 2^53; and spec 5 §7's server-calculated values show in the rendered cells, stale while in flight.

#include <QColor>
#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QInputMethodEvent>
#include <QList>
#include <QPointF>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariant>
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <map>
#include <memory>
#include <morph/qt_quick/backend.hpp>
#include <morph/qt_quick/components.hpp>
#include <morph/qt_quick/theme.hpp>
#include <morph/reactive/testing/manual_scheduler.hpp>
#include <morph/testing/step_executor.hpp>
#include <morph/ui/host.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/theme.hpp>
#include <morph/ui/workspace.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qt_quick/kinds.hpp"
#include "qt_quick/wide_rows_document.hpp"
#include "qt_quick_harness.hpp"
#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
namespace detail = morph::qt_quick::detail;
using morph::qt_quick::testing::Scene;
using ui::testing::corpusCatalog;
using ui::testing::KindedError;
using ui::testing::loadOrFail;
using ui::testing::readJson;
using ui::testing::RecordingHost;
using ui::testing::ScriptedDispatcher;
using namespace std::chrono_literals;

namespace {

/// One client on the Qt Quick backend: the scene, a session over a manual clock, a scripted dispatcher and a host.
struct QtHarness {
    Scene scene;
    morph::reactive::testing::ManualScheduler scheduler;
    ui::Session session{scene.runtime(),
                        ui::SessionOptions{.scheduler = &scheduler,
                                           .clock = [this] { return scheduler.now(); },
                                           .keepUnused = std::chrono::minutes{5},
                                           .catalog = corpusCatalog(),
                                           .classify = [](std::exception_ptr const& error) -> std::string {
                                               try {
                                                   std::rethrow_exception(error);
                                               } catch (KindedError const& kinded) {
                                                   return kinded.kind;
                                               } catch (...) {
                                                   return "error";
                                               }
                                           }}};
    ScriptedDispatcher dispatcher{scene.owner()};
    RecordingHost host;
    ui::Interpreter interpreter{session, dispatcher, ui::InterpreterOptions{.host = &host}};

    std::unique_ptr<ui::Screen> mount(std::string_view text) {
        auto screen = interpreter.mount(loadOrFail(text, corpusCatalog()), {}, scene.backend());
        if (!screen) {
            FAIL(screen.error().message());
        }
        scene.settle();
        return std::move(*screen);
    }

    void reply(std::size_t index, std::string json) {
        dispatcher.reply(index, std::move(json));
        scene.settle();
    }

    void advance(std::chrono::milliseconds delta) {
        scheduler.advance(delta);
        scene.settle();
    }

    /// The widget whose test id is @p testId.
    static detail::ItemBase const& widget(std::string_view testId) {
        detail::ItemBase const* const found = detail::findWidget(detail::toQString(testId));
        if (found == nullptr) {
            FAIL("no widget with test id " << testId);
        }
        return *found;
    }

    /// Every widget whose test id is @p testId, in the order the window shows them, top to bottom.
    static std::vector<detail::ItemBase const*> widgets(std::string_view testId) {
        std::vector<detail::ItemBase const*> found;
        for (detail::ItemBase const* const candidate : detail::liveWidgets()) {
            if (candidate->item() != nullptr && candidate->item()->objectName() == detail::toQString(testId)) {
                found.push_back(candidate);
            }
        }
        std::ranges::sort(found, [](detail::ItemBase const* lhs, detail::ItemBase const* rhs) {
            return lhs->item()->mapToScene(QPointF{0, 0}).y() < rhs->item()->mapToScene(QPointF{0, 0}).y();
        });
        return found;
    }

    /// Clicks a widget, at its control when it has one.
    void click(std::string_view testId) {
        detail::ItemBase const& target = widget(testId);
        QQuickItem const* clicked = target.focusTarget();
        if (clicked == nullptr) {
            clicked = target.item();
        }
        REQUIRE(clicked != nullptr);
        scene.click(*clicked);
    }
};

constexpr char const* kBehaviour = R"({
  "vocab": "ui/1", "id": "behaviour",
  "state": { "count": { "init": 0 }, "pick": { "init": "a" }, "kept": { "init": "a" }, "name": { "init": "" },
             "keepOpen": { "init": false } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "count", "text": { "fn": "format", "args": [ "{0}", { "ref": "count" } ] } },
    { "kind": "button", "testId": "add", "label": "Add",
      "onClick": [ { "set": "count", "value": { "fn": "add", "args": [ { "ref": "count" }, 1 ] } } ] },
    { "kind": "select", "testId": "refused", "style": "radio", "options": { "lit": [ "a", "b" ] },
      "selected": { "ref": "kept" } },
    { "kind": "select", "testId": "taken", "style": "radio", "options": { "lit": [ "a", "b" ] },
      "selected": { "ref": "pick" }, "onChoose": [ { "set": "pick", "value": { "ref": "event" } } ] },
    { "kind": "textInput", "testId": "name", "value": { "ref": "name" },
      "onChange": [ { "set": "name", "value": { "ref": "event" } } ] },
    { "kind": "text", "testId": "echo", "text": { "ref": "name" } },
    { "kind": "button", "testId": "open", "label": "Open", "onClick": { "open": "dlg" } },
    { "kind": "checkbox", "testId": "keepOpen", "label": "Keep open", "checked": { "ref": "keepOpen" },
      "onToggle": [ { "set": "keepOpen", "value": { "ref": "event" } } ] },
    { "kind": "dialog", "id": "dlg", "title": "Hello",
      "onDismiss": [ { "if": [ { "ref": "keepOpen" }, [ { "open": "dlg" } ] ] } ],
      "children": [ { "kind": "text", "testId": "inside", "text": "Inside" } ] } ] } })";

QList<QQuickItem*> radiosOf(std::string_view testId) {
    QQuickItem* const control = qobject_cast<QQuickItem*>(QtHarness::widget(testId).part("control"));
    REQUIRE(control != nullptr);
    return Scene::itemsOf(*control, "QQuickRadioButton");
}

}  // namespace

TEST_CASE("qt_quick interpreter: a bound property follows its value", "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kBehaviour);
    CHECK(QtHarness::widget("count").shownText() == "0");
    h.click("add");
    h.click("add");
    CHECK(QtHarness::widget("count").shownText() == "2");
    CHECK(readJson(*screen, R"({"ref": "count"})") == "2");
}

// Mutations: end the give-up as the chord's handler returns (what Esc set reaches the field on a later turn, which
// commits it); let the popup close without it; never end it (the field that stays commits nothing when it is left).
TEST_CASE("qt_quick interpreter: what a document's Esc hides or closes commits nothing", "[qt_quick][interpreter]") {
    QtHarness h;
    auto const mounted = [&h](std::string_view view) {
        auto screen = h.mount(R"({"vocab": "ui/1", "id": "esc", "state": {
              "open": {"type": "bool", "init": true}, "commits": {"type": "int", "init": 0}}, "view": )" +
                              std::string{view} + "}");
        QtHarness::widget("field").takeFocus();
        h.scene.type(QStringLiteral("ab"));
        return screen;
    };
    std::string const field = R"({"kind": "textInput", "label": "f", "testId": "field", "visible": {"ref": "open"},
        "onCommit": [{"set": "commits", "value": {"fn": "add", "args": [{"ref": "commits"}, 1]}}]})";
    SECTION("a chord hides the field") {
        auto const screen = mounted(R"({"kind": "column", "keys": {"Esc": [{"set": "open", "value": false}]},
                                        "children": [)" +
                                    field + "]}");
        h.scene.key(Qt::Key_Escape);
        CHECK(readJson(*screen, R"({"ref": "open"})") == "false");
        CHECK(readJson(*screen, R"({"ref": "commits"})") == "0");
    }
    SECTION("a dialog closes over the field") {
        auto const screen = mounted(R"({"kind": "dialog", "id": "d", "title": "D", "open": {"ref": "open"},
                                        "onDismiss": [{"set": "open", "value": false}], "children": [)" +
                                    field + "]}");
        h.scene.key(Qt::Key_Escape);
        CHECK(readJson(*screen, R"({"ref": "open"})") == "false");
        CHECK(readJson(*screen, R"({"ref": "commits"})") == "0");
    }
    SECTION("a field that stays commits when it is left") {
        auto const screen = mounted(R"({"kind": "column", "keys": {"Esc": [{"set": "commits", "value": 0}]},
                                        "children": [)" +
                                    field + R"(, {"kind": "button", "label": "b", "onClick": []}]})");
        h.scene.key(Qt::Key_Escape);
        CHECK(readJson(*screen, R"({"ref": "commits"})") == "0");
        h.scene.key(Qt::Key_Tab);
        CHECK(readJson(*screen, R"({"ref": "commits"})") == "1");
    }
    SECTION("what is typed after it commits, also from an input method and when another field is clicked") {
        auto const screen = mounted(R"({"kind": "column", "keys": {"Esc": [{"set": "commits", "value": 0}]},
                                        "children": [)" +
                                    field + R"(, {"kind": "textInput", "label": "o", "testId": "other"}]})");
        h.scene.key(Qt::Key_Escape);
        if (GENERATE(false, true)) {
            QInputMethodEvent composed;
            composed.setCommitString(QStringLiteral("c"));
            QCoreApplication::sendEvent(h.scene.window().activeFocusItem(), &composed);
        } else {
            h.scene.type(QStringLiteral("c"));
        }
        CHECK(QtHarness::widget("field").shownText() == "abc");
        h.scene.click(*QtHarness::widget("other").item());
        CHECK(readJson(*screen, R"({"ref": "commits"})") == "1");
    }
}

// A page inside a locale scope: the scope is a slot over a holder column, so the page's parent is no longer the
// window's root. Mutation: lay the page out only when its parent is a root (the sheet keeps a zero size).
TEST_CASE("qt_quick interpreter: a page inside a locale scope mounts, lays out and has its size",
          "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "around",
      "view": { "kind": "localeScope", "locale": "de", "children": [
        { "kind": "page", "testId": "sheet", "width": 210000, "height": 297000, "a11y": { "name": "Sheet" }, "children": [
          { "kind": "pageRegion", "anchor": "top", "children": [
            { "kind": "text", "testId": "total", "text": { "fn": "money", "args": [ { "lit": { "num": 123450, "den": 100, "dp": 2 } }, "EUR" ] } } ] } ] } ] } })");
    h.scene.settle();
    constexpr double kPixelsPerMm = 96.0 / 25.4;
    QQuickItem const* const sheet = QtHarness::widget("sheet").item();
    REQUIRE(sheet != nullptr);
    CHECK(sheet->width() == Catch::Approx(210 * kPixelsPerMm).margin(1));
    CHECK(sheet->height() == Catch::Approx(297 * kPixelsPerMm).margin(1));
    CHECK(QtHarness::widget("total").shownText() == "1.234,50\u00a0\u20ac");
}

TEST_CASE("qt_quick interpreter: a refused selection snaps back, an accepted one stays", "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kBehaviour);
    auto const& refused = dynamic_cast<detail::SelectImpl const&>(QtHarness::widget("refused"));
    auto const& taken = dynamic_cast<detail::SelectImpl const&>(QtHarness::widget("taken"));
    CHECK(refused.shownText() == "a");
    h.scene.click(*radiosOf("refused").at(1));
    CHECK(refused.shownText() == "a");
    CHECK(radiosOf("refused").at(0)->property("checked").toBool());
    CHECK_FALSE(radiosOf("refused").at(1)->property("checked").toBool());
    h.scene.click(*radiosOf("taken").at(1));
    CHECK(taken.shownText() == "b");
    CHECK(readJson(*screen, R"({"ref": "pick"})") == R"("b")");
}

TEST_CASE("qt_quick interpreter: typing into a controlled input keeps the cursor", "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kBehaviour);
    auto const& name = dynamic_cast<detail::TextInputImpl const&>(QtHarness::widget("name"));
    h.click("name");
    h.scene.type(QStringLiteral("abc"));
    CHECK(QtHarness::widget("echo").shownText() == "abc");
    name.moveCursor(1);
    h.scene.type(QStringLiteral("X"));
    CHECK(name.shownText() == "aXbc");
    CHECK(QtHarness::widget("echo").shownText() == "aXbc");
    CHECK(name.cursor() == 2);
}

TEST_CASE("qt_quick interpreter: a dialog dismisses and reopens, and a document that keeps it open keeps it open",
          "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kBehaviour);
    h.click("open");
    REQUIRE(detail::findWidget(QStringLiteral("inside")) != nullptr);
    CHECK(QtHarness::widget("inside").item()->isVisible());
    h.scene.key(Qt::Key_Escape);
    CHECK(detail::findWidget(QStringLiteral("inside")) == nullptr);
    h.click("open");
    REQUIRE(detail::findWidget(QStringLiteral("inside")) != nullptr);
    h.scene.key(Qt::Key_Escape);
    CHECK(detail::findWidget(QStringLiteral("inside")) == nullptr);
    h.click("keepOpen");
    h.click("open");
    h.scene.key(Qt::Key_Escape);
    REQUIRE(detail::findWidget(QStringLiteral("inside")) != nullptr);
    CHECK(QtHarness::widget("inside").item()->isVisible());
}

namespace {

constexpr char const* kFrames = R"({
  "vocab": "ui/1", "id": "frames",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "one": { "model": "sample", "action": "Lims_ListResults" },
               "two": { "model": "sample", "action": "Lims_ListSamples" } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "a", "text": { "fn": "format", "args": [ "{0}", { "ref": "one.a" } ] } },
    { "kind": "text", "testId": "b", "text": { "fn": "format", "args": [ "{0}", { "ref": "one.b" } ] } },
    { "kind": "text", "testId": "c", "text": { "fn": "format", "args": [ "{0}", { "ref": "one.c" } ] } },
    { "kind": "text", "testId": "d", "text": { "fn": "format", "args": [ "{0}", { "ref": "two.d" } ] } } ] } })";

}  // namespace

TEST_CASE("qt_quick interpreter: a flush that changes several values is one frame", "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kFrames);
    int frames = 0;
    QObject::connect(&h.scene.window(), &QQuickWindow::frameSwapped, &h.scene.window(), [&frames] { ++frames; });
    h.scene.settle();
    frames = 0;
    std::size_t const one = h.dispatcher.last("Lims_ListResults");
    std::size_t const two = h.dispatcher.last("Lims_ListSamples");
    h.reply(one, R"({"a":1,"b":2,"c":3})");
    CHECK(QtHarness::widget("a").shownText() == "1");
    CHECK(QtHarness::widget("c").shownText() == "3");
    CHECK(frames == 1);
    // A second flush in a later turn of the loop is a frame of its own: the count measures frames.
    h.reply(two, R"({"d":4})");
    CHECK(QtHarness::widget("d").shownText() == "4");
    CHECK(frames == 2);
}

namespace {

constexpr char const* kList = R"({
  "vocab": "ui/1", "id": "list",
  "state": { "rows": { "init": { "lit": [ { "id": 1, "name": "one" }, { "id": 2, "name": "two" }, { "id": 3, "name": "three" } ] } } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "reverse", "label": "reverse",
      "onClick": [ { "set": "rows", "value": { "lit": [ { "id": 3, "name": "three" }, { "id": 2, "name": "two" }, { "id": 1, "name": "one" } ] } } ] },
    { "kind": "button", "testId": "front", "label": "front",
      "onClick": [ { "set": "rows", "value": { "lit": [ { "id": 0, "name": "zero" }, { "id": 1, "name": "one" }, { "id": 2, "name": "two" }, { "id": 3, "name": "three" } ] } } ] },
    { "kind": "button", "testId": "append", "label": "append",
      "onClick": [ { "set": "rows", "value": { "lit": [ { "id": 1, "name": "one" }, { "id": 2, "name": "two" }, { "id": 3, "name": "three" }, { "id": 4, "name": "four" } ] } } ] },
    { "kind": "button", "testId": "remove", "label": "remove",
      "onClick": [ { "set": "rows", "value": { "lit": [ { "id": 1, "name": "one" }, { "id": 3, "name": "three" } ] } } ] },
    { "kind": "button", "testId": "rename", "label": "rename",
      "onClick": [ { "set": "rows", "value": { "lit": [ { "id": 1, "name": "uno" }, { "id": 2, "name": "two" }, { "id": 3, "name": "three" } ] } } ] },
    { "kind": "forEach", "rows": { "ref": "rows" }, "key": { "row": "id" },
      "children": [ { "kind": "textInput", "testId": "cell", "value": { "row": "name" } } ] } ] } })";

std::vector<std::string> cellTexts() {
    std::vector<detail::ItemBase const*> const cells = QtHarness::widgets("cell");
    std::vector<std::string> texts;
    texts.reserve(cells.size());
    for (detail::ItemBase const* const cell : cells) {
        texts.push_back(cell->shownText());
    }
    return texts;
}

std::vector<QQuickItem*> cellItems() {
    std::vector<detail::ItemBase const*> const cells = QtHarness::widgets("cell");
    std::vector<QQuickItem*> items;
    items.reserve(cells.size());
    for (detail::ItemBase const* const cell : cells) {
        items.push_back(cell->item());
    }
    return items;
}

// The container the rows are in: the forEach's stack, the first container up from a cell that holds every row.
detail::ContainerCore& rowsContainer() {
    detail::ContainerCore* container = QtHarness::widget("cell").container();
    while (container != nullptr && container->children().size() < 3) {
        auto const* const holder = dynamic_cast<detail::ItemBase const*>(container);
        container = holder != nullptr ? holder->container() : nullptr;
    }
    REQUIRE(container != nullptr);
    return *container;
}

}  // namespace

TEST_CASE("qt_quick interpreter: a list change moves the fewest rows and keeps every kept row's item",
          "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kList);
    CHECK(cellTexts() == std::vector<std::string>{"one", "two", "three"});
    std::vector<QQuickItem*> const before = cellItems();
    detail::ContainerCore const& rows = rowsContainer();

    SECTION("reversing three rows is two moves") {
        h.click("reverse");
        CHECK(cellTexts() == std::vector<std::string>{"three", "two", "one"});
        CHECK(rows.restacks() == 2);
        std::vector<QQuickItem*> const after = cellItems();
        CHECK(after == std::vector<QQuickItem*>{before.at(2), before.at(1), before.at(0)});
    }
    SECTION("an insert at the front is one move") {
        h.click("front");
        CHECK(cellTexts() == std::vector<std::string>{"zero", "one", "two", "three"});
        CHECK(rows.restacks() == 1);
    }
    SECTION("an append and a removal move nothing") {
        h.click("append");
        CHECK(cellTexts() == std::vector<std::string>{"one", "two", "three", "four"});
        h.click("remove");
        CHECK(cellTexts() == std::vector<std::string>{"one", "three"});
        CHECK(rows.restacks() == 0);
        CHECK(cellItems() == std::vector<QQuickItem*>{before.at(0), before.at(2)});
    }
    SECTION("an update changes the row in place") {
        h.click("rename");
        CHECK(cellTexts() == std::vector<std::string>{"uno", "two", "three"});
        CHECK(rows.restacks() == 0);
        CHECK(cellItems() == before);
    }
}

TEST_CASE("qt_quick interpreter: focus and a half-typed edit survive a reorder", "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kList);
    detail::ItemBase const& two = *QtHarness::widgets("cell").at(1);
    h.scene.click(*two.focusTarget());
    h.scene.type(QStringLiteral("!"));
    REQUIRE(two.focusTarget()->hasActiveFocus());
    // The reverse button takes no focus from a click: focus moves only when the user moves it.
    two.focusTarget()->forceActiveFocus();
    detail::ItemBase const& reverse = QtHarness::widget("reverse");
    reverse.relay().fire(QStringLiteral("click"));
    h.scene.settle();
    CHECK(cellTexts() == std::vector<std::string>{"three", "two!", "one"});
    CHECK(two.focusTarget()->hasActiveFocus());
}

namespace {

constexpr char const* kKeys = R"({
  "vocab": "ui/1", "id": "keys",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "results": { "model": "sample", "action": "Lims_ListResults" } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "picked", "text": { "fn": "format", "args": [ "{0}", { "ref": "grid.selection" } ] } },
    { "kind": "table", "id": "grid", "rows": { "query": "results" }, "key": { "row": "id" }, "selectionMode": "multiple",
      "columns": [ { "label": "Name", "cell": { "kind": "text", "testId": "name", "text": { "row": "name" } } } ] } ] } })";

}  // namespace

TEST_CASE("qt_quick interpreter: a table row keyed above 2^53 is selected and reported exactly",
          "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(kKeys);
    h.reply(0, R"([{"id":9007199254740993,"name":"big"},{"id":9007199254740994,"name":"bigger"}])");
    std::vector<detail::ItemBase const*> const names = QtHarness::widgets("name");
    REQUIRE(names.size() == 2);
    // The row is the cell's container's container: the cell sits in the column that holds the row's scope.
    detail::ContainerCore* const holder = names.at(1)->container();
    REQUIRE(holder != nullptr);
    auto const* const row = dynamic_cast<detail::TableRowImpl*>(holder);
    detail::ItemBase const* rowBase = row;
    if (rowBase == nullptr) {
        auto const* const inner = dynamic_cast<detail::ItemBase const*>(holder);
        REQUIRE(inner != nullptr);
        rowBase = dynamic_cast<detail::TableRowImpl*>(inner->container());
    }
    REQUIRE(rowBase != nullptr);
    CHECK(rowBase->read("rowKey").toString() == QStringLiteral("i:9007199254740994"));
    h.scene.click(*rowBase->item());
    CHECK(readJson(*screen, R"({"ref": "grid.selection"})") == "[9007199254740994]");
}

namespace {

// Spec 5 §7: each row keeps a draft, previews a calculation through a debounced row query, and shows the result,
// stale while a newer one is in flight.
constexpr char const* kCalc = R"({
  "vocab": "ui/1", "id": "calc", "showErrors": "always",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "results": { "model": "sample", "action": "Lims_ListResults" } },
  "view": { "kind": "table", "id": "grid", "rows": { "query": "results" }, "key": { "row": "id" },
    "scope": {
      "state": { "draft": { "init": { "row": "inputs" } } },
      "queries": { "calc": { "model": "sample", "action": "Lims_EvaluateResult", "debounce": 300,
                             "body": { "obj": { "resultId": { "row": "id" }, "inputs": { "ref": "draft" } } } } } },
    "columns": [
      { "label": "Mass", "cell": { "kind": "textInput", "id": "mass", "testId": "mass", "commitOn": "change",
                                   "value": { "ref": "draft.mass" },
                                   "onChange": [ { "set": "draft.mass", "value": { "ref": "event" } } ] } },
      { "label": "Result", "cell": { "kind": "text", "testId": "result",
                                     "text": { "fn": "format", "args": [ "{0}", { "fn": "coalesce", "args": [ { "ref": "calc.concentration" }, { "row": "concentration" } ] } ] },
                                     "stale": { "pending": "calc" } } },
      { "label": "Error", "cell": { "kind": "text", "testId": "error", "text": { "fn": "coalesce", "args": [ { "error": "calc" }, "" ] } } } ] } })";

constexpr char const* kRows = R"([
  {"id":1,"inputs":{"mass":"10"},"mass":10,"concentration":1},
  {"id":2,"inputs":{"mass":"20"},"mass":20,"concentration":2}])";

detail::ItemBase const& cell(std::string_view testId, std::size_t row) {
    std::vector<detail::ItemBase const*> const found = QtHarness::widgets(testId);
    REQUIRE(found.size() > row);
    return *found.at(row);
}

std::unique_ptr<ui::Screen> mountRows(QtHarness& h) {
    auto screen = h.mount(kCalc);
    h.reply(0, kRows);
    REQUIRE(h.dispatcher.count("Lims_EvaluateResult") == 2);
    h.reply(1, R"({"concentration":1})");
    h.reply(2, R"({"concentration":2})");
    return screen;
}

}  // namespace

TEST_CASE("qt_quick interpreter: server-calculated values show in their row, stale while a newer one is in flight",
          "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = mountRows(h);
    CHECK(cell("result", 0).shownText() == "1");
    CHECK(cell("result", 1).shownText() == "2");
    CHECK(cell("mass", 0).shownText() == "10");
    CHECK(cell("result", 0).item()->opacity() == 1.0);

    // The user types into row 1: its result is stale, never blank, until the calculation replies.
    // End after the click: where a click lands in the text depends on the font's glyph widths, and the column is
    // narrow enough that the centre of the field can fall between the two digits.
    h.scene.click(*cell("mass", 0).focusTarget());
    h.scene.key(Qt::Key_End);
    h.scene.type(QStringLiteral("5"));
    CHECK(cell("mass", 0).shownText() == "105");
    CHECK(cell("result", 0).read("stale").toBool());
    CHECK(cell("result", 0).item()->opacity() < 1.0);
    CHECK(cell("result", 0).shownText() == "1");
    CHECK_FALSE(cell("result", 1).read("stale").toBool());
    h.advance(300ms);
    std::size_t const first = h.dispatcher.last("Lims_EvaluateResult");
    CHECK(h.dispatcher.calls.at(first).body == R"({"inputs":{"mass":"105"},"resultId":1})");

    // A newer edit supersedes it: the older reply is dropped, the newer one shows.
    h.scene.type(QStringLiteral("0"));
    h.advance(300ms);
    std::size_t const second = h.dispatcher.last("Lims_EvaluateResult");
    REQUIRE(second == first + 1);
    h.reply(second, R"({"concentration":1050})");
    h.reply(first, R"({"concentration":105})");
    CHECK(cell("result", 0).shownText() == "1050");
    CHECK_FALSE(cell("result", 0).read("stale").toBool());
    CHECK(cell("result", 1).shownText() == "2");
}

TEST_CASE("qt_quick interpreter: a failed calculation keeps the stale value and shows the row's error",
          "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = mountRows(h);
    h.scene.click(*cell("mass", 1).focusTarget());
    h.scene.type(QStringLiteral("1"));
    h.advance(300ms);
    std::size_t const call = h.dispatcher.last("Lims_EvaluateResult");
    h.dispatcher.fail(call, "offline", "no connection");
    h.scene.settle();
    CHECK(cell("result", 1).shownText() == "2");
    // Not a refusal: the row shows the generic sentence, and the failure's own text goes to the log.
    CHECK(cell("error", 1).shownText() == "This could not be completed.");
    CHECK(cell("error", 0).shownText().empty());
}

// A `form` node renders through Qt Quick: the forms engine's view tree, typed into on the real engine, submits the
// exact body through the model alias.
TEST_CASE("qt_quick interpreter: a form document renders and submits", "[qt_quick][interpreter][forms]") {
    QtHarness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "capture",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "column", "children": [
        { "kind": "form", "id": "cap", "model": "sample", "action": "Lims_CaptureConcentration",
          "fields": { "note": { "label": "Remarks" } } },
        { "kind": "text", "testId": "ready", "text": { "if": [ { "ref": "cap.ready" }, "ready", "not ready" ] } } ] } })");
    CHECK(QtHarness::widget("label_note").shownText() == "Remarks");
    CHECK(QtHarness::widget("ready").shownText() == "not ready");
    h.click("field_sampleId");
    h.scene.type(QStringLiteral("9007199254740993"));
    h.click("field_concentration");
    h.scene.type(QStringLiteral("12.5"));
    CHECK(QtHarness::widget("ready").shownText() == "ready");
    REQUIRE(h.dispatcher.count("Lims_CaptureConcentration") >= 1);
    auto const& call = h.dispatcher.calls.at(h.dispatcher.last("Lims_CaptureConcentration"));
    CHECK(call.body == R"({"sampleId":9007199254740993,"concentration":{"num":1250,"den":100,"dp":2}})");
}

// Mutation: put the ` *` suffix back on the cell's label (the label reads `Sample *` and the cell shows two marks).
TEST_CASE("qt_quick interpreter: a required form field shows one required mark, its control's",
          "[qt_quick][interpreter][forms]") {
    QtHarness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "capture",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "form", "id": "cap", "model": "sample", "action": "Lims_CaptureConcentration" } })");
    CHECK(QtHarness::widget("label_sampleId").shownText() == "Sample");
    QQuickItem* const cell = QtHarness::widget("cell_sampleId").item();
    REQUIRE(cell != nullptr);
    int marks = 0;
    for (QQuickItem const* const text : Scene::itemsOf(*cell, "QQuickText")) {
        if (text->isVisible() && text->property("text").toString().contains(QLatin1Char('*'))) {
            ++marks;
        }
    }
    CHECK(marks == 1);
}

// Mutation: tell the inputs their label is never shown (no caption is visible).
TEST_CASE("qt_quick interpreter: a standalone input draws its caption above the control when the document asks",
          "[qt_quick][interpreter][forms]") {
    QtHarness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "captions",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "column", "children": [
        { "kind": "textInput", "testId": "shownText", "label": "Name", "showLabel": true },
        { "kind": "select", "testId": "shownSelect", "label": "Grade", "showLabel": true },
        { "kind": "dateTimeInput", "testId": "shownWhen", "label": "When", "showLabel": true },
        { "kind": "textInput", "testId": "named", "label": "Hidden caption" },
        { "kind": "form", "id": "cap", "model": "sample", "action": "Lims_CaptureConcentration" } ] } })");
    auto const captionOf = [](std::string_view testId) -> QQuickItem const& {
        QQuickItem const* const item = QtHarness::widget(testId).item();
        REQUIRE(item != nullptr);
        auto const* const caption = item->findChild<QQuickItem*>(QStringLiteral("caption"));
        REQUIRE(caption != nullptr);
        return *caption;
    };
    for (auto const& [testId, text] :
         {std::pair{"shownText", "Name"}, std::pair{"shownSelect", "Grade"}, std::pair{"shownWhen", "When"}}) {
        INFO(testId);
        QQuickItem const& caption = captionOf(testId);
        CHECK(caption.isVisible());
        CHECK(caption.property("text").toString() == QString::fromUtf8(text));
        // The control sits under it.
        QQuickItem const* const control = qobject_cast<QQuickItem*>(QtHarness::widget(testId).part("control"));
        REQUIRE(control != nullptr);
        CHECK(control->y() >= caption.height());
    }
    CHECK_FALSE(captionOf("named").isVisible());
    // In a form the cell's label is the caption, and the input draws none.
    CHECK_FALSE(captionOf("field_sampleId").isVisible());
    CHECK_FALSE(QtHarness::widget("field_sampleId").read("labelShown").toBool());
    CHECK(QtHarness::widget("label_sampleId").shownText() == "Sample");
}

// A `collection` node renders through Qt Quick: the rows' exact cells, the confirm dialog gating a row action, and
// the row editor in its dialog, submitting through the model alias.
TEST_CASE("qt_quick interpreter: a collection document lists, confirms and edits", "[qt_quick][interpreter][forms]") {
    QtHarness h;
    h.dispatcher.autoReply.emplace("Lims_ListSamples", R"({"rows":[{"id":9007199254740993,"name":"Water"}]})");
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "samples",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "collection", "model": "sample", "action": "Lims_ListSamples" } })");
    CHECK(QtHarness::widget("collection_title").shownText() == "Samples");
    CHECK(QtHarness::widget("cell_name_9007199254740993").shownText() == "Water");
    h.click("rowAction_Lims_DeleteSample_9007199254740993");
    h.scene.settle();
    CHECK(h.dispatcher.count("Lims_DeleteSample") == 0);
    h.click("confirm_accept");
    h.scene.settle();
    REQUIRE(h.dispatcher.count("Lims_DeleteSample") == 1);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_DeleteSample")).body == R"({"id":9007199254740993})");
    h.click("rowOpen_9007199254740993");
    h.scene.settle();
    CHECK(QtHarness::widget("field_sampleId").shownText() == "9007199254740993");
    h.click("field_concentration");
    h.scene.type(QStringLiteral("2"));
    REQUIRE(h.dispatcher.count("Lims_CaptureConcentration") >= 1);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_CaptureConcentration")).body ==
          R"({"sampleId":9007199254740993,"concentration":{"num":200,"den":100,"dp":2}})");
}

// A `wizard` node renders through Qt Quick: Next waits for the step's success, and the second step is prefilled from
// the first, exactly.
TEST_CASE("qt_quick interpreter: a wizard document steps on", "[qt_quick][interpreter][forms]") {
    QtHarness h;
    h.dispatcher.autoReply.emplace("Lims_CaptureConcentration", R"({"ok":true})");
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "flow",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "wizard", "model": "sample", "action": "Lims_CaptureConcentration" } })");
    CHECK(QtHarness::widget("wizard_title").shownText() == "Capture flow  (1 / 2)");
    h.click("field_sampleId");
    h.scene.type(QStringLiteral("9007199254740993"));
    h.click("field_concentration");
    h.scene.type(QStringLiteral("1"));
    REQUIRE(h.dispatcher.count("Lims_CaptureConcentration") >= 1);
    h.click("wizardNext");
    h.scene.settle();
    CHECK(QtHarness::widget("wizard_title").shownText() == "Capture flow  (2 / 2)");
    CHECK(QtHarness::widget("field_sampleId").shownText() == "9007199254740993");
    REQUIRE(h.dispatcher.count("Lims_ConfirmSample") == 1);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_ConfirmSample")).body == R"({"sampleId":9007199254740993})");
}

namespace {

/// A host that places screens itself: it only records where a document asks to go.
class PlacingHost final : public ui::DocumentScreenHost {
public:
    PlacingHost(QtHarness& harness, ui::DocumentScreenHostOptions options)
        : DocumentScreenHost{harness.session, harness.dispatcher, std::move(options)} {}

    using DocumentScreenHost::onNavigate;

    void onNavigate(std::string_view screenId, ui::ParamMap const& params) override {
        static_cast<void>(params);
        navigated.emplace_back(screenId);
    }

    std::vector<std::string> navigated;
};

constexpr char const* kPlaced = R"({
  "vocab": "ui/1", "id": "placed", "title": "Placed",
  "state": { "count": { "init": 0 } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "placed.count", "text": { "fn": "format", "args": [ "{0}", { "ref": "count" } ] } },
    { "kind": "button", "testId": "placed.more", "label": "more",
      "onClick": [ { "set": "count", "value": { "fn": "add", "args": [ { "ref": "count" }, 1 ] } } ] } ] } })";

}  // namespace

// Mutation: have rootOf answer null for a document screen (the host cannot reach the screen's item).
TEST_CASE("qt_quick interpreter: a host mounts a document through DocumentScreenHost and places its root item",
          "[qt_quick]") {
    QtHarness h;
    std::shared_ptr<ui::Document const> const placed = loadOrFail(kPlaced, corpusCatalog());
    PlacingHost host{h, ui::DocumentScreenHostOptions{
                            .documents = [&placed](std::string_view id) -> std::shared_ptr<ui::Document const> {
                                return id == "placed" ? placed : nullptr;
                            },
                            .backend = &h.scene.backend(),
                            .guard = {},
                            .application = nullptr,
                            .diagnostics = {}}};
    auto mounted = host.mount("placed", ui::ParamMap{});
    REQUIRE(mounted.has_value());
    h.scene.settle();
    ui::Widget const* const root = ui::DocumentScreenHost::rootOf(**mounted);
    REQUIRE(root != nullptr);
    QQuickItem& item = Scene::itemOf(*root);

    // The host puts the item in its own layout; the screen keeps working there.
    QQuickItem* const original = item.parentItem();
    QQuickItem place{h.scene.window().contentItem()};
    item.setParentItem(&place);
    QQuickItem const* const count = QtHarness::widget("placed.count").item();
    REQUIRE(count != nullptr);
    CHECK(place.isAncestorOf(count));
    CHECK((*mounted)->title().get() == "Placed");
    h.scene.click(*QtHarness::widget("placed.more").item());
    h.scene.settle();
    CHECK(count->property("text").toString() == QStringLiteral("1"));
    item.setParentItem(original);
}

namespace {

/// A shell page: a document host over one backend of a window that holds several.
class PageHost final : public ui::DocumentScreenHost {
public:
    using ui::DocumentScreenHost::DocumentScreenHost;
    using ui::DocumentScreenHost::onNavigate;
    void onNavigate(std::string_view screenId, ui::ParamMap const& params) override {
        static_cast<void>(screenId);
        static_cast<void>(params);
    }
};

/// Screen A runs a mutation that changes `T_Row`, and draws a table whose tone is no tone (one diagnostic).
constexpr char const* kPageA = R"({
  "vocab": "ui/1", "id": "pageA",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "mutations": { "rename": { "model": "sample", "action": "Push_RenameAll" } },
  "view": { "kind": "column", "children": [
    { "kind": "textInput", "testId": "inputA" },
    { "kind": "button", "testId": "renameA", "label": "rename", "onClick": { "run": "rename" } },
    { "kind": "table", "rows": { "lit": [ { "id": 1 } ] }, "rowTone": "purple",
      "columns": [ { "id": "id", "label": "Id" } ] } ] } })";

/// Screen B shows the rows of `T_Row`, and an input echoed in a text.
constexpr char const* kPageB = R"({
  "vocab": "ui/1", "id": "pageB",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "rows": { "model": "sample", "action": "Push_ListRows" } },
  "view": { "kind": "column", "children": [
    { "kind": "textInput", "id": "typed", "testId": "inputB" },
    { "kind": "text", "testId": "echoB", "text": { "fn": "coalesce", "args": [ { "ref": "typed.draft" }, "" ] } },
    { "kind": "text", "testId": "countB", "text": { "fn": "format", "args": [ "{0}",
        { "fn": "count", "args": [ { "fn": "coalesce", "args": [ { "query": "rows" }, { "lit": [] } ] } ] } ] } } ] } })";

/// Two pages of one window, each a `qt_quick::Backend` on an item of its own, over one engine, one `Components`
/// and one `Session`. Destroyed pages first, then the session, then the backends, then the engine.
struct TwoPages {
    morph::testing::StepExecutor owner;
    morph::reactive::Runtime runtime{owner};
    QQmlEngine engine;
    QQuickWindow window;
    QQuickItem left;
    QQuickItem right;
    QTemporaryDir dir;
    morph::qt_quick::Components components;
    std::optional<morph::qt_quick::Backend> first;
    std::optional<morph::qt_quick::Backend> second;
    morph::reactive::testing::ManualScheduler scheduler;
    ui::Session session{runtime, ui::SessionOptions{.scheduler = &scheduler,
                                                    .clock = [this] { return scheduler.now(); },
                                                    .keepUnused = std::chrono::minutes{5},
                                                    .catalog = corpusCatalog(),
                                                    .classify = {}}};
    ScriptedDispatcher dispatcher{owner};
    std::map<std::string, std::shared_ptr<ui::Document const>, std::less<>> documents{
        {"pageA", loadOrFail(kPageA, corpusCatalog())}, {"pageB", loadOrFail(kPageB, corpusCatalog())}};
    std::vector<ui::Refusal> diagnosticsA;
    std::vector<ui::Refusal> diagnosticsB;
    std::optional<PageHost> hostA;
    std::optional<PageHost> hostB;
    std::unique_ptr<ui::ScreenHandle> screenA;
    std::unique_ptr<ui::ScreenHandle> screenB;

    TwoPages() {
        window.resize(800, 600);
        left.setParentItem(window.contentItem());
        right.setParentItem(window.contentItem());
        left.setSize(QSizeF{400, 600});
        right.setPosition(QPointF{400, 0});
        right.setSize(QSizeF{400, 600});
        REQUIRE(dir.isValid());
        QString const path = dir.filePath(QStringLiteral("BrandInput.qml"));
        QFile file{path};
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write("import QtQuick\nimport MorphUi\nMorphTextInput { property bool brand: true }\n");
        file.close();
        components.addHost("BrandInput", 1, QUrl::fromLocalFile(path));
        window.show();
        REQUIRE(QTest::qWaitForWindowExposed(&window));
    }
    TwoPages(TwoPages const&) = delete;
    TwoPages& operator=(TwoPages const&) = delete;
    TwoPages(TwoPages&&) = delete;
    TwoPages& operator=(TwoPages&&) = delete;
    // A throw while the pages go ends the test run, which is what a broken teardown should do.
    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~TwoPages() {
        screenB.reset();
        screenA.reset();
        hostB.reset();
        hostA.reset();
        settle();
    }

    void restyle() { REQUIRE(components.restyle(engine, "textInput", "BrandInput").has_value()); }

    void makeFirst() {
        first.emplace(engine, left, morph::qt_quick::BackendOptions{.components = &components});
        hostA.emplace(session, dispatcher,
                      ui::DocumentScreenHostOptions{
                          .documents = lookup(),
                          .backend = &*first,
                          .diagnostics = [this](ui::Refusal const& refusal) { diagnosticsA.push_back(refusal); }});
        auto mounted = hostA->mount("pageA", {});
        REQUIRE(mounted.has_value());
        screenA = std::move(*mounted);
        settle();
    }

    void makeSecond() {
        second.emplace(engine, right, morph::qt_quick::BackendOptions{.components = &components});
        hostB.emplace(session, dispatcher,
                      ui::DocumentScreenHostOptions{
                          .documents = lookup(),
                          .backend = &*second,
                          .diagnostics = [this](ui::Refusal const& refusal) { diagnosticsB.push_back(refusal); }});
        auto mounted = hostB->mount("pageB", {});
        REQUIRE(mounted.has_value());
        screenB = std::move(*mounted);
        settle();
    }

    [[nodiscard]] std::function<std::shared_ptr<ui::Document const>(std::string_view)> lookup() const {
        return [this](std::string_view id) -> std::shared_ptr<ui::Document const> {
            auto const found = documents.find(id);
            return found == documents.end() ? nullptr : found->second;
        };
    }

    void settle() {
        for (int round = 0; round < 20; ++round) {
            owner.runAll();
            QCoreApplication::sendPostedEvents();
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            if (owner.pending() == 0) {
                break;
            }
        }
    }

    void click(std::string_view testId) {
        QQuickItem const* const item = QtHarness::widget(testId).item();
        REQUIRE(item != nullptr);
        settle();
        QTest::mouseClick(&window, Qt::LeftButton, {}, Scene::centreOf(*item));
        settle();
    }
};

[[nodiscard]] bool branded(std::string_view testId) {
    QQuickItem const* const item = QtHarness::widget(testId).item();
    REQUIRE(item != nullptr);
    return item->property("brand").toBool();
}

}  // namespace

// Mutation (the control below): map the restyle after the first page made its input, and that page is unrestyled.
TEST_CASE("qt_quick interpreter: several pages of one window share the engine, the restyles and the session",
          "[qt_quick][interpreter]") {
    TwoPages pages;
    pages.restyle();
    pages.makeFirst();
    pages.makeSecond();
    REQUIRE(pages.dispatcher.count("Push_ListRows") == 1);
    pages.dispatcher.reply(pages.dispatcher.last("Push_ListRows"), R"([{"code":"a","name":"x"}])");
    pages.settle();
    CHECK(QtHarness::widget("countB").shownText() == "1");
    // Both pages' inputs are the restyle, made by their own backends.
    CHECK(branded("inputA"));
    CHECK(branded("inputB"));
    // A mutation on page A refreshes the query page B shows.
    pages.click("renameA");
    REQUIRE(pages.dispatcher.count("Push_RenameAll") == 1);
    pages.dispatcher.reply(pages.dispatcher.last("Push_RenameAll"), "null");
    pages.settle();
    CHECK(pages.dispatcher.count("Push_ListRows") == 2);
    pages.dispatcher.reply(pages.dispatcher.last("Push_ListRows"),
                           R"([{"code":"a","name":"x"},{"code":"b","name":"y"}])");
    pages.settle();
    CHECK(QtHarness::widget("countB").shownText() == "2");
    // Each page's host hears only its own screen's diagnostics.
    REQUIRE_FALSE(pages.diagnosticsA.empty());
    for (ui::Refusal const& refusal : pages.diagnosticsA) {
        CHECK(refusal.document == "pageA");
    }
    CHECK(pages.diagnosticsB.empty());
    // Destroying page A leaves page B working.
    pages.screenA.reset();
    pages.hostA.reset();
    pages.first.reset();
    pages.settle();
    pages.click("inputB");
    for (char const letter : {'h', 'i'}) {
        QTest::sendKeyEvent(QTest::Click, &pages.window, static_cast<Qt::Key>(Qt::Key_A + (letter - 'a')),
                            QString{QChar{letter}}, Qt::NoModifier);
    }
    pages.settle();
    CHECK(QtHarness::widget("echoB").shownText() == "hi");
}

TEST_CASE("qt_quick interpreter: a restyle mapped after a page made its input reaches only pages made later",
          "[qt_quick][interpreter]") {
    TwoPages pages;
    pages.makeFirst();
    pages.restyle();
    pages.makeSecond();
    CHECK_FALSE(branded("inputA"));
    CHECK(branded("inputB"));
}

// Mutation: lower `table` without `empty` (no empty state is mounted).
TEST_CASE(
    "qt_quick interpreter: a document-authored column role reaches its default cell, and a custom cell ignores it",
    "[qt_quick][interpreter]") {
    QtHarness harness;
    auto const screen = harness.mount(R"({
      "vocab": "ui/1", "id": "columnRole", "state": { "rows": { "init": { "lit": [ { "id": 1, "note": "n" } ] } } },
      "view": { "kind": "table", "testId": "grid", "rows": { "ref": "rows" },
                "columns": [
                  { "id": "note", "label": "Note" },
                  { "id": "id", "label": "Id", "role": "muted" },
                  { "label": "Custom", "role": "muted",
                    "cell": { "kind": "text", "testId": "custom", "text": { "row": "note" } } } ] } })");
    static_cast<void>(screen);
    QQuickItem const* const table = QtHarness::widget("grid").item();
    REQUIRE(table != nullptr);
    QQuickItem const* const body = table->property("content").value<QQuickItem*>();
    REQUIRE(body != nullptr);
    REQUIRE(body->childItems().size() == 1);  // one row
    QQuickItem const* const row = body->childItems().front();
    QQuickItem const* const rowContent = row->property("content").value<QQuickItem*>();
    REQUIRE(rowContent != nullptr);
    REQUIRE(rowContent->childItems().size() == 3);  // note, id, custom
    // The first cell (here, "note") is wrapped one level deeper, in interpreter.hpp's own `holding()` column (which
    // keeps the row's scope alive for as long as it is mounted) -- the second and third columns are not, so they
    // are checked directly, keeping this test about the role field rather than the unrelated holding() wrapper.
    // The column with no role given (the common case, every pre-existing document) renders Normal, unchanged.
    CHECK(rowContent->childItems().at(0)->property("role").toInt() == 0);
    // The column with role: "muted" and no cell generates a default text cell in that role.
    CHECK(rowContent->childItems().at(1)->property("role").toInt() == 1);
    // A column with its own `.cell` has nothing generated for it to apply a role to: the custom cell's own `text`
    // node controls its own role, unaffected by the column's `role` key.
    QQuickItem const* const customCell = QtHarness::widget("custom").item();
    REQUIRE(customCell != nullptr);
    CHECK(customCell->property("role").toInt() == 0);
}

TEST_CASE("qt_quick interpreter: a table's empty state is drawn while its rows are an empty list",
          "[qt_quick][interpreter]") {
    QtHarness harness;
    auto const screen = harness.mount(R"({
      "vocab": "ui/1", "id": "empty", "state": { "rows": { "init": { "lit": [] } } },
      "view": { "kind": "table", "testId": "list", "rows": { "ref": "rows" },
                "columns": [ { "id": "name", "label": "Name" } ],
                "empty": [ { "kind": "emptyState", "testId": "nothing", "title": "No rows yet" } ] } })");
    QQuickItem const* const nothing = QtHarness::widget("nothing").item();
    REQUIRE(nothing != nullptr);
    CHECK(nothing->isVisible());
    CHECK(nothing->property("title").toString() == QStringLiteral("No rows yet"));
    QQuickItem const* const table = QtHarness::widget("list").item();
    REQUIRE(table != nullptr);
    CHECK_FALSE(table->isVisible());
}

// Mutation: leave the share out of the switch's slot (it is its case's width), or let the case keep its own share (it
// takes 30 % of the slot).
TEST_CASE("qt_quick interpreter: a switch sized as a share of its row is that share, and its case fills it",
          "[qt_quick][interpreter][percent]") {
    QtHarness h;
    auto const screen = h.mount(R"({ "vocab": "ui/1", "id": "share", "view": { "kind": "row", "testId": "row",
      "sizing": { "lit": { "fixed": 80 } }, "children": [
        { "kind": "switch", "testId": "slot", "on": 1, "sizing": { "lit": { "percent": 30 } }, "cases": [
          { "when": 1, "children": [ { "kind": "text", "testId": "inside", "text": "inside" } ] } ] },
        { "kind": "spacer", "sizing": { "lit": { "stretch": 1 } } } ] } })");
    qreal const row = QtHarness::widget("row").item()->width();
    CHECK(QtHarness::widget("slot").item()->width() == Catch::Approx(0.3 * row).margin(0.7));
    CHECK(QtHarness::widget("inside").item()->width() == Catch::Approx(0.3 * row).margin(0.7));
}

namespace {

/// A host whose only screen is a headed one, and whose navigations open nothing.
class HeadedHost final : public ui::DocumentScreenHost {
public:
    HeadedHost(QtHarness& harness, std::shared_ptr<ui::Document const> headed)
        : DocumentScreenHost{harness.session, harness.dispatcher, options(harness, std::move(headed))} {}

    using DocumentScreenHost::onNavigate;
    void onNavigate(std::string_view /*screenId*/, ui::ParamMap const& /*params*/) override {}

private:
    static ui::DocumentScreenHostOptions options(QtHarness& harness, std::shared_ptr<ui::Document const> headed) {
        ui::DocumentScreenHostOptions made;
        made.documents = [headed = std::move(headed)](std::string_view id) {
            return id == "headed" ? headed : std::shared_ptr<ui::Document const>{};
        };
        made.backend = &harness.scene.backend();
        return made;
    }
};

}  // namespace

// A screen's actions in an overlay's footer are the theme's action gap apart, as the same actions are in a head.
// Mutation: leave `overlayActions` a Row of gap 2 (the footer's actions stay 8 px apart at a gap of 12).
TEST_CASE("qt_quick interpreter: a screen opened as a dialog spaces its actions by the theme's action gap",
          "[qt_quick][interpreter]") {
    QtHarness h;
    ui::ThemeValues values = ui::themeValues();
    values.dimensions.insert_or_assign("actions.gap", 12.0);
    REQUIRE(morph::qt_quick::applyTheme(h.scene.engine(), values).empty());
    HeadedHost host{h, loadOrFail(R"({ "vocab": "ui/1", "id": "headed", "title": "Sign",
      "actions": [ { "id": "cancel", "label": "Cancel", "onClick": [] },
                   { "id": "sign", "label": "Sign", "emphasis": "primary", "onClick": [] } ],
      "view": { "kind": "text", "text": "Sign this?" } })",
                                  corpusCatalog())};
    ui::Workspace shell{h.scene.runtime(), h.scene.backend(), host, ui::WorkspaceOptions{}};
    ui::NavigateRequest request;
    request.screen = "headed";
    request.as = "dialog";
    REQUIRE(shell.openOverlay(request).has_value());
    h.scene.settle();
    QQuickItem const& cancel = *QtHarness::widget("overlay_action_cancel").item();
    QQuickItem const& sign = *QtHarness::widget("overlay_action_sign").item();
    qreal const between = sign.mapToScene(QPointF{0, 0}).x() - cancel.mapToScene(QPointF{cancel.width(), 0}).x();
    CHECK(between == Catch::Approx(12.0).margin(0.5));
}

// The head's trail is mounted from the workspace: its tools and its actions are the theme's action gap apart, to
// within the whole pixel the layout rounds a tool's width up to. Mutation: build the trail as a Row of gap 1 again (4
// px), or leave its ForEach stacks out of the row of actions (the gap within a part is 0).
TEST_CASE("qt_quick interpreter: a screen's head trail spaces its tools and actions by the theme's action gap",
          "[qt_quick][interpreter]") {
    for (double const gap : {0.0, 12.0}) {
        CAPTURE(gap);
        QtHarness h;
        ui::ThemeValues values = ui::themeValues();
        values.dimensions.insert_or_assign("actions.gap", gap);
        REQUIRE(morph::qt_quick::applyTheme(h.scene.engine(), values).empty());
        qreal const expected = gap > 0 ? gap : 8.0;
        h.scene.window().resize(1200, 400);
        HeadedHost host{h, loadOrFail(R"({ "vocab": "ui/1", "id": "headed", "title": "Samples",
          "tools": [ { "id": "q", "kind": "search", "label": "Search", "placeholder": "Sample ID" },
                     { "id": "lab", "kind": "select", "label": "Lab", "options": { "lit": ["North", "South"] } } ],
          "actions": [ { "id": "save", "label": "Save", "onClick": [] },
                       { "id": "print", "label": "Print", "onClick": [] } ],
          "view": { "kind": "text", "text": "Samples" } })",
                                      corpusCatalog())};
        ui::Workspace shell{h.scene.runtime(),      h.scene.backend(), host,
                            ui::WorkspaceOptions{}, nullptr,           ui::HeadPlacement::External};
        REQUIRE(shell.open("headed", {}).has_value());
        h.scene.settle();
        ui::HeadParts parts = shell.headPartsForActive();
        ui::Mounted const trail{h.scene.runtime(), h.scene.backend(), std::move(parts.trail)};
        h.scene.settle();
        auto const left = [](char const* id) { return QtHarness::widget(id).item()->mapToScene(QPointF{0, 0}).x(); };
        auto const right = [](char const* id) {
            QQuickItem const& item = *QtHarness::widget(id).item();
            return item.mapToScene(QPointF{item.width(), 0}).x();
        };
        CHECK(left("head_tool_lab") - right("head_tool_q") == Catch::Approx(expected).margin(1.0));
        CHECK(left("head_action_save") - right("head_tool_lab") == Catch::Approx(expected).margin(1.0));
        CHECK(left("head_action_print") - right("head_action_save") == Catch::Approx(expected).margin(1.0));
    }
}

// Mutation: tell a source table that realizes every row no window in `realizeWindow` (`totalRows` stays -1, the rows
// plane has no height, and the rows fall outside the table). Not built on this host: Qt Quick does not configure here.
TEST_CASE("qt_quick interpreter: a rows table below its threshold draws its rows", "[qt_quick][interpreter]") {
    QtHarness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "few", "state": { "rows": { "init": { "lit": [
        { "id": 1, "n": "one" }, { "id": 2, "n": "two" }, { "id": 3, "n": "three" } ] } } },
      "view": { "kind": "table", "testId": "list", "id": "t", "rows": { "ref": "rows" }, "key": { "row": "id" },
                "columns": [ { "id": "n", "label": "Name" } ] } })");
    h.scene.settle();
    QQuickItem* const table = QtHarness::widget("list").item();
    REQUIRE(table != nullptr);
    CHECK(table->property("totalRows").toLongLong() == 3);
    CHECK(table->property("sourceContentHeight").toReal() > 0);
    for (QString const& name : {QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three")}) {
        INFO(name.toStdString());
        QQuickItem const* shown = nullptr;
        QList<QQuickItem*> pending{table};
        while (!pending.isEmpty() && shown == nullptr) {
            QQuickItem const* const item = pending.takeLast();
            if (item->isVisible() && item->property("text").toString() == name) {
                shown = item;
            }
            pending.append(item->childItems());
        }
        REQUIRE(shown != nullptr);
        QPointF const at = shown->mapToItem(table, QPointF{0, 0});
        CHECK(shown->height() > 0);
        CHECK(at.y() >= 0);
        CHECK(at.y() + shown->height() <= table->height() + 0.5);
    }
}

// Mutation: keep a height measured before the column window is laid out as the row's floor (MorphTableRow.qml's
// `measuredEpoch` the plain `windowEpoch`): every row then stays as tall as its cells wrapped at the header widths,
// hundreds of pixels, and the viewport realizes a handful of rows.
// Mutation: drop the report `layoutRows` makes after it changes the rows' heights (MorphTable.qml): the table keeps
// the rows its first report asked for, from heights measured at the header widths, until it is scrolled.
TEST_CASE(
    "qt_quick interpreter: a document table windowed by its cells sizes its rows by the laid-out columns, and "
    "realizes its viewport at mount",
    "[qt_quick][interpreter][table]") {
    QtHarness h;
    h.scene.window().resize(1280, 800);
    h.scene.settle();
    // 80 rows of 300 columns: past the cells a document's rows realize in full, so the rows are windowed and each
    // places its cells in the column window the mount lays out.
    bench::WideTableSource const source{{.rows = 80, .columns = 300, .seed = 7}};
    auto const screen = h.mount(bench::wideRowsDocument(source));
    QQuickItem const* const table = QtHarness::widget("wide").item();
    REQUIRE(table != nullptr);
    REQUIRE(table->property("arranged").toBool());
    auto* const flick = table->findChild<QQuickItem*>(QStringLiteral("flick"));
    REQUIRE(flick != nullptr);
    auto const* const plane = table->property("content").value<QQuickItem*>();
    REQUIRE(plane != nullptr);

    // Every realized row is as tall as its cells measure in the window: none keeps a height from before it.
    auto const checkRows = [&] {
        std::size_t rows = 0;
        for (QQuickItem const* const row : plane->childItems()) {
            if (row->property("viewRow").toInt() < 0) {
                continue;
            }
            ++rows;
            INFO("view row " << row->property("viewRow").toInt());
            double const measured = row->property("measuredHeight").toReal();
            CHECK(measured > 0);
            CHECK(row->height() == Catch::Approx(measured));
        }
        CHECK(rows > 0);
    };
    checkRows();

    // The rows in view, counted by the tallest a realized row measures, are realized at the mount, without a scroll:
    // the table reports its range again once its rows' real heights replace the estimate. A table over its own rows
    // keeps the same rule ("a virtualized table realizes its viewport at mount" in test_qt_quick_table.cpp).
    double tallest = 0;
    for (QQuickItem const* const row : plane->childItems()) {
        if (row->property("viewRow").toInt() >= 0) {
            tallest = std::max(tallest, row->property("measuredHeight").toReal());
        }
    }
    REQUIRE(tallest > 0);
    auto const inView = static_cast<int>(std::floor(flick->height() / tallest));
    INFO("flick height " << flick->height() << ", tallest row " << tallest);
    CHECK(inView >= 20);
    CHECK(table->property("realizedCount").toInt() >= inView);
}

// A table whose every cell is realized learns its columns' widths a column at a time, and each width changes the
// column window. A row measures its cells once for the window it settles in, not once per change: the measures stay a
// small multiple of the cells, however many columns report.
// Mutation: place a row at once for every change of the column window (MorphTableRow.qml's `onWindowColumnsChanged`
// calling `place`): each cell is then measured about fifty times.
TEST_CASE("qt_quick interpreter: a document table that realizes every cell measures each a bounded number of times",
          "[qt_quick][interpreter][table]") {
    QtHarness h;
    h.scene.window().resize(1280, 800);
    h.scene.settle();
    // 80 rows of 30 columns: under the column and cell thresholds, so every row and every column is realized.
    bench::WideTableSource const source{{.rows = 80, .columns = 30, .seed = 7}};
    auto const screen = h.mount(bench::wideRowsDocument(source));
    QQuickItem const* const table = QtHarness::widget("wide").item();
    REQUIRE(table != nullptr);
    REQUIRE(table->property("arranged").toBool());
    CHECK(table->property("realizedCount").toInt() == 80);
    CHECK(table->property("realizedColumnCount").toInt() == 30);
    auto const* const plane = table->property("content").value<QQuickItem*>();
    REQUIRE(plane != nullptr);
    int cells = 0;
    for (QQuickItem const* const row : plane->childItems()) {
        if (row->property("viewRow").toInt() < 0) {
            continue;
        }
        auto const* const content = row->property("content").value<QQuickItem*>();
        REQUIRE(content != nullptr);
        for (QQuickItem const* const cell : content->childItems()) {
            if (cell->isVisible()) {
                ++cells;
            }
        }
    }
    REQUIRE(cells == 80 * 30);
    int const measures = table->property("rowMeasures").toInt();
    INFO("measures " << measures << " over " << cells << " cells, column window changes "
                     << table->property("windowEpoch").toInt());
    CHECK(measures <= 4 * cells);
}

namespace {

// The theme's default error colour, which the chart below draws only its band and its x line in.
bool isErrColour(QColor const& colour) {
    constexpr QRgb kErr = 0xc62828;
    return std::abs(colour.red() - qRed(kErr)) <= 8 && std::abs(colour.green() - qGreen(kErr)) <= 8 &&
           std::abs(colour.blue() - qBlue(kErr)) <= 8;
}

}  // namespace

// Mutation: leave `xTicks`, `xLines` or `bands` out of the map ChartImpl::setData writes (the item then has none,
// and nothing on the window is the error colour), or skip the bands in MorphChart.qml (no row then holds the band's
// edge).
TEST_CASE("qt_quick interpreter: a document chart's ticks, x line and band reach the item and are drawn",
          "[qt_quick][interpreter][chart]") {
    QtHarness h;
    h.scene.window().resize(400, 300);
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "annotated",
      "view": { "kind": "chart", "testId": "chart", "summary": "Annotated", "yMin": 0, "yMax": 10,
        "series": [ { "points": { "lit": [ { "v": 2 }, { "v": 3 }, { "v": 4 } ] }, "y": { "row": "v" } } ],
        "xTicks": [ { "value": 0, "label": "first" }, { "value": 2, "label": "last" } ],
        "xLines": [ { "value": 1, "label": "change", "tone": "err" } ],
        "bands": [ { "from": 6, "to": 8, "label": "zone", "tone": "err" } ] } })");
    QQuickItem const* const item = QtHarness::widget("chart").item();
    REQUIRE(item != nullptr);
    QVariantMap const chart = item->property("chart").toMap();
    QVariantList const ticks = chart.value(QStringLiteral("xTicks")).toList();
    REQUIRE(ticks.size() == 2);
    CHECK(ticks.at(1).toMap().value(QStringLiteral("text")).toString() == QStringLiteral("last"));
    QVariantList const lines = chart.value(QStringLiteral("xLines")).toList();
    REQUIRE(lines.size() == 1);
    CHECK(lines.at(0).toMap().value(QStringLiteral("value")).toDouble() == 1.0);
    CHECK(lines.at(0).toMap().value(QStringLiteral("tone")).toInt() == static_cast<int>(ui::Tone::Err));
    QVariantList const bands = chart.value(QStringLiteral("bands")).toList();
    REQUIRE(bands.size() == 1);
    CHECK(bands.at(0).toMap().value(QStringLiteral("from")).toDouble() == 6.0);
    CHECK(bands.at(0).toMap().value(QStringLiteral("to")).toDouble() == 8.0);
    CHECK(bands.at(0).toMap().value(QStringLiteral("label")).toString() == QStringLiteral("zone"));
    // Drawn: the band's two edges are rows of the error colour across most of the plot.
    QImage const image = h.scene.window().grabWindow();
    int wideRows = 0;
    for (int y = 0; y < image.height(); ++y) {
        int count = 0;
        for (int x = 0; x < image.width(); ++x) {
            count += isErrColour(image.pixelColor(x, y)) ? 1 : 0;
        }
        wideRows += count > image.width() / 2 ? 1 : 0;
    }
    CHECK(wideRows >= 2);
}

namespace {

// The theme's default first chart colour, which the box below is outlined in.
bool isChartOneColour(QColor const& colour) {
    constexpr QRgb kChartOne = 0x0072b2;
    return std::abs(colour.red() - qRed(kChartOne)) <= 8 && std::abs(colour.green() - qGreen(kChartOne)) <= 8 &&
           std::abs(colour.blue() - qBlue(kChartOne)) <= 8;
}

}  // namespace

// Mutation: leave `box` out of the point ChartImpl::setData writes (the item then has none and draws nothing), or skip
// the boxes in MorphChart.qml (no row then holds the box's edges or its median).
TEST_CASE("qt_quick interpreter: a document box plot reaches the item with its five numbers and is drawn",
          "[qt_quick][interpreter][chart]") {
    QtHarness h;
    h.scene.window().resize(400, 300);
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "box",
      "view": { "kind": "chart", "testId": "chart", "summary": "One laboratory", "yMin": 0, "yMax": 10,
        "series": [ { "points": { "lit": [ { "lo": 1, "a": 3, "m": 5, "b": 7, "hi": 9 } ] }, "y": { "row": "m" },
                      "style": "box", "low": { "row": "lo" }, "q1": { "row": "a" }, "q3": { "row": "b" },
                      "high": { "row": "hi" } } ] } })");
    QQuickItem const* const item = QtHarness::widget("chart").item();
    REQUIRE(item != nullptr);
    QVariantMap const chart = item->property("chart").toMap();
    QVariantList const series = chart.value(QStringLiteral("series")).toList();
    REQUIRE(series.size() == 1);
    CHECK(series.at(0).toMap().value(QStringLiteral("style")).toInt() == static_cast<int>(ui::ChartStyle::Box));
    QVariantList const points = series.at(0).toMap().value(QStringLiteral("points")).toList();
    REQUIRE(points.size() == 1);
    QVariantMap const box = points.at(0).toMap().value(QStringLiteral("box")).toMap();
    CHECK(box.value(QStringLiteral("low")).toDouble() == 1.0);
    CHECK(box.value(QStringLiteral("q1")).toDouble() == 3.0);
    CHECK(box.value(QStringLiteral("q3")).toDouble() == 7.0);
    CHECK(box.value(QStringLiteral("high")).toDouble() == 9.0);
    CHECK(points.at(0).toMap().value(QStringLiteral("y")).toDouble() == 5.0);
    CHECK_FALSE(points.at(0).toMap().contains(QStringLiteral("base")));
    // Drawn: the box's two edges and its median are rows of the series colour across most of the plot's width.
    QImage const image = h.scene.window().grabWindow();
    int wideRows = 0;
    for (int y = 0; y < image.height(); ++y) {
        int count = 0;
        for (int x = 0; x < image.width(); ++x) {
            count += isChartOneColour(image.pixelColor(x, y)) ? 1 : 0;
        }
        wideRows += count > image.width() / 2 ? 1 : 0;
    }
    CHECK(wideRows >= 3);
}

// Mutation: leave `stacked`, `base` or `xTo` out of the map ChartImpl::setData writes (the item then lacks the key).
TEST_CASE("qt_quick interpreter: a stacked chart and a histogram reach the item with their bases and edges",
          "[qt_quick][interpreter][chart]") {
    QtHarness h;
    auto stacked = h.mount(R"({
      "vocab": "ui/1", "id": "stacked",
      "view": { "kind": "chart", "testId": "chart", "summary": "Two plants", "stacked": true,
        "series": [ { "label": "A", "points": { "lit": [ { "v": 2 } ] }, "y": { "row": "v" }, "style": "bars" },
                    { "label": "B", "points": { "lit": [ { "v": 3 } ] }, "y": { "row": "v" }, "style": "bars" } ] } })");
    QVariantMap const chart = QtHarness::widget("chart").item()->property("chart").toMap();
    CHECK(chart.value(QStringLiteral("stacked")).toBool());
    QVariantList const series = chart.value(QStringLiteral("series")).toList();
    REQUIRE(series.size() == 2);
    QVariantMap const top = series.at(1).toMap().value(QStringLiteral("points")).toList().at(0).toMap();
    CHECK(top.value(QStringLiteral("base")).toDouble() == 2.0);
    CHECK(top.value(QStringLiteral("y")).toDouble() == 5.0);
    stacked.reset();
    h.scene.settle();
    auto const histogram = h.mount(R"({
      "vocab": "ui/1", "id": "bins",
      "view": { "kind": "chart", "testId": "bins", "summary": "Results",
        "series": [ { "points": { "lit": [ { "x": 0, "t": 5, "v": 2 } ] }, "y": { "row": "v" }, "x": { "row": "x" },
                      "xTo": { "row": "t" }, "style": "histogram" } ] } })");
    QVariantMap const binChart = QtHarness::widget("bins").item()->property("chart").toMap();
    QVariantMap const bin = binChart.value(QStringLiteral("series"))
                                .toList()
                                .at(0)
                                .toMap()
                                .value(QStringLiteral("points"))
                                .toList()
                                .at(0)
                                .toMap();
    CHECK(bin.value(QStringLiteral("xTo")).toDouble() == 5.0);
    CHECK_FALSE(binChart.value(QStringLiteral("stacked")).toBool());
}

namespace {

// A document's table over rows, grouped, whose heading names its group.
constexpr char const* kGrouped = R"({
  "vocab": "ui/1", "id": "grouped",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "results": { "model": "sample", "action": "Lims_ListResults" } },
  "view": { "kind": "table", "id": "grid", "rows": { "query": "results" }, "key": { "row": "id" },
    "group": { "by": { "row": "g" }, "heading": { "kind": "text", "testId": "heading", "text": { "row": "key" } } },
    "columns": [
      { "label": "Name", "cell": { "kind": "text", "text": { "row": "name" } } },
      { "label": "Mass", "cell": { "kind": "text", "text": { "row": "mass" } } } ] } })";

}  // namespace

// Mutation: sum the table's `widths` for a heading (empty once the mount arranges the columns: the heading is 0 wide).
TEST_CASE("qt_quick interpreter: a group heading of a document's table goes across its columns",
          "[qt_quick][interpreter][table]") {
    QtHarness h;
    auto const screen = h.mount(kGrouped);
    h.reply(0, R"([{"id":1,"g":"water","name":"first sample","mass":10},
                   {"id":2,"g":"water","name":"second sample","mass":20}])");
    std::vector<detail::ItemBase const*> const headings = QtHarness::widgets("heading");
    REQUIRE_FALSE(headings.empty());
    QQuickItem const& heading = *headings.front()->item();
    CHECK(heading.width() >= 100.0);
    // One line, not one letter per line.
    CHECK(heading.height() < 40.0);
}
