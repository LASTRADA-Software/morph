// SPDX-License-Identifier: Apache-2.0
//
// Where a key or a press goes on the real Qt Quick engine: chords against a control's own keys, the focus of what
// opens and what is hidden, keeping the focused control in view, and the parts of a table that are no row.

#include <QAccessible>
#include <QAccessibleInterface>
#include <QAccessibleValueInterface>
#include <QPoint>
#include <QQuickItem>
#include <QRectF>
#include <QString>
#include <QTest>
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qt_quick/context.hpp"
#include "qt_quick_harness.hpp"

namespace ui = morph::ui;
using morph::qt_quick::testing::Scene;

namespace {

using Chords = std::vector<std::string>;

// Whether the item with the keyboard focus is @p widget's or inside it.
bool focusWithin(Scene& scene, ui::Widget const& widget) {
    QQuickItem const* const focused = scene.window().activeFocusItem();
    QQuickItem const& item = Scene::itemOf(widget);
    return focused != nullptr && (focused == &item || item.isAncestorOf(focused));
}

ui::Key key(std::string text) { return ui::Key{std::move(text)}; }

std::vector<ui::SelectOption> letters() {
    return {
        {.key = key("a"), .label = "Alpha"}, {.key = key("b"), .label = "Beta"}, {.key = key("c"), .label = "Gamma"}};
}

/// The items under @p item named @p name, in their visual order.
QList<QQuickItem*> named(QQuickItem& item, QString const& name) {
    QList<QQuickItem*> found = Scene::itemsOf(item, "QQuickItem");
    found.removeIf([&name](QQuickItem const* candidate) { return candidate->objectName() != name; });
    return found;
}

}  // namespace

// Mutation: a dialog's chords attached to its item in the page, which no key of the popup reaches.
TEST_CASE("qt_quick input: a chord declared on a dialog or a drawer runs", "[qt_quick]") {
    Scene scene;
    auto const run = [&scene](auto& overlay) {
        std::vector<std::string> heard;
        overlay.setKeys({"Ctrl+S"}, [&heard](std::string chord) { heard.push_back(std::move(chord)); });
        auto input = scene.backend().createTextInput(&overlay, ui::TextInputMode::SingleLine);
        overlay.setOpen(true);
        scene.settle();
        input->focus();
        scene.key(Qt::Key_S, Qt::ControlModifier);
        CHECK(heard == Chords{"Ctrl+S"});
    };
    SECTION("dialog") {
        auto dialog = scene.backend().createDialog(nullptr);
        run(*dialog);
    }
    SECTION("drawer") {
        auto drawer = scene.backend().createDrawer(nullptr, ui::Side::End);
        run(*drawer);
    }
}

// Mutation: a dialog that opens leaving the focus on nothing inside it.
TEST_CASE("qt_quick input: Enter runs an opened dialog's default before anything in it was pressed", "[qt_quick]") {
    Scene scene;
    auto dialog = scene.backend().createDialog(nullptr);
    int runs = 0;
    dialog->setKeys({"Enter"}, [&runs](std::string const&) { ++runs; });
    auto text = scene.backend().createText(dialog.get());
    text->setText("Delete it?");
    dialog->setOpen(true);
    scene.settle();
    scene.key(Qt::Key_Return);
    CHECK(runs == 1);
}

// Mutation: the closed drop-down taking Enter, or a letter that belongs to a chord, before the containers see it.
TEST_CASE("qt_quick input: a closed drop-down leaves Enter and chords to its containers", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    std::vector<std::string> heard;
    column->setKeys({"Enter", "Ctrl+B"}, [&heard](std::string chord) { heard.push_back(std::move(chord)); });
    auto select = scene.backend().createSelect(column.get(), ui::SelectStyle::Dropdown);
    select->setOptions(letters());
    select->setSelected(key("a"));
    int chosen = 0;
    select->setOnSelect([&chosen](ui::Key const&) { ++chosen; });
    scene.settle();
    select->focus();
    scene.key(Qt::Key_Return);
    CHECK(heard == Chords{"Enter"});
    scene.key(Qt::Key_B, Qt::ControlModifier);
    CHECK(heard == Chords{"Enter", "Ctrl+B"});
    CHECK(chosen == 0);
}

// Mutation: Enter bubbling on after a commit the field refused (the default runs with the date the text is not).
TEST_CASE("qt_quick input: Enter on a text that is no date does not reach the container's default", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    int runs = 0;
    column->setKeys({"Enter"}, [&runs](std::string const&) { ++runs; });
    auto date = scene.backend().createDateTimeInput(column.get(), ui::DateMode::Date, 0);
    scene.settle();
    date->focus();
    scene.type(QStringLiteral("99"));
    scene.key(Qt::Key_Return);
    CHECK(runs == 0);
}

// Mutations: say nothing of the refused text (a tab closed by the chord drops it without a question), or not before
// the chord runs; say nothing when the value held comes back.
TEST_CASE("qt_quick input: text a field cannot read is told before a chord of its container runs", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    std::vector<std::string> events;
    column->setKeys({"Ctrl+W"}, [&events](std::string const&) { events.emplace_back("close"); });
    auto const told = [&events](bool unreadable) { events.emplace_back(unreadable ? "unreadable" : "read"); };
    std::unique_ptr<ui::FieldWidget> field;
    bool const date = GENERATE(true, false);
    CAPTURE(date);
    if (date) {
        auto made = scene.backend().createDateTimeInput(column.get(), ui::DateMode::Date, 0);
        made->setOnUnreadable(told);
        field = std::move(made);
    } else {
        auto made = scene.backend().createColorInput(column.get());
        made->setOnUnreadable(told);
        field = std::move(made);
    }
    scene.settle();
    field->focus();
    scene.type(QStringLiteral("99"));
    CHECK(events.empty());
    scene.key(Qt::Key_W, Qt::ControlModifier);
    CHECK(events == std::vector<std::string>{"unreadable", "close"});
    if (date) {
        scene.type(QStringLiteral("2026-10-04"));
        scene.key(Qt::Key_Return);
        CHECK(events.size() == 2);  // `onChange` says it
        scene.key(Qt::Key_Backspace);
        scene.type(QStringLiteral("4"));
        scene.key(Qt::Key_Return);
        CHECK(events.back() == "read");
    }
}

// Mutation: `setFocusRow` left out (the focus ring stays where the row was).
TEST_CASE("qt_quick input: a table's focus told by its row moves the mark alone", "[qt_quick]") {
    Scene scene;
    auto table = scene.backend().createTable(nullptr);
    table->setColumns({{.label = "Name", .width = ui::Sizing::fixed(12)}, {.label = "Mass"}});
    table->setFocusCell(2, 1);
    table->setFocusRow(7);
    QQuickItem const& item = Scene::itemOf(*table);
    CHECK(item.property("focusedRowIndex").toInt() == 7);
    CHECK(item.property("focusedColumnIndex").toInt() == 1);
}

// Mutation: a segment pressed without taking the focus (Right goes to whatever held it).
TEST_CASE("qt_quick input: a click on a segment takes the keyboard focus", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto before = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    auto select = scene.backend().createSelect(column.get(), ui::SelectStyle::Segmented);
    select->setOptions(letters());
    std::optional<ui::Key> chosen;
    select->setOnSelect([&](ui::Key const& picked) {
        chosen = picked;
        select->setSelected(chosen);
    });
    scene.settle();
    before->focus();
    QList<QQuickItem*> const segments = named(Scene::itemOf(*select), QStringLiteral("segment"));
    REQUIRE(segments.size() == 3);
    scene.click(*segments.at(1));
    REQUIRE(chosen == key("b"));
    CHECK(focusWithin(scene, *select));
    scene.key(Qt::Key_Right);
    CHECK(chosen == key("c"));
}

// Mutation: hiding a field without taking the focus out of its inner control (keys go on editing what is not shown).
TEST_CASE("qt_quick input: a hidden colour input or radio select gives up the focus", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    std::unique_ptr<ui::FieldWidget> field;
    SECTION("colour") { field = scene.backend().createColorInput(column.get()); }
    SECTION("radio") {
        auto radio = scene.backend().createSelect(column.get(), ui::SelectStyle::Radio);
        radio->setOptions(letters());
        field = std::move(radio);
    }
    scene.settle();
    field->focus();
    scene.settle();
    REQUIRE(focusWithin(scene, *field));
    field->setVisible(false);
    scene.settle();
    CHECK_FALSE(focusWithin(scene, *field));
}

// Mutation: a dialog's body that does not follow the focus (the last field stays below the fold).
TEST_CASE("qt_quick input: a tall dialog scrolls to the field that takes the focus", "[qt_quick]") {
    Scene scene;
    auto dialog = scene.backend().createDialog(nullptr);
    std::vector<std::unique_ptr<ui::TextInputWidget>> fields;
    fields.reserve(60);
    for (int at = 0; at < 60; ++at) {
        fields.push_back(scene.backend().createTextInput(dialog.get(), ui::TextInputMode::SingleLine));
    }
    dialog->setOpen(true);
    scene.settle();
    QQuickItem const& last = Scene::itemOf(*fields.back());
    auto const bottom = [&last] { return last.mapRectToScene(QRectF{0, 0, last.width(), last.height()}).bottom(); };
    REQUIRE(bottom() > scene.window().height());
    fields.back()->focus();
    scene.settle();
    CHECK(bottom() <= scene.window().height());
}

// Mutation: a page region centring its content in a stated height.
TEST_CASE("qt_quick input: a page region of a stated height packs its content at the top", "[qt_quick]") {
    Scene scene;
    auto page = scene.backend().createPage(
        nullptr, {.width = ui::Mm{210}, .height = ui::Mm{297}, .margins = ui::PageMargins{ui::Mm{10}}});
    auto region = scene.backend().createPageRegion(page.get(), {.anchor = ui::PageAnchor::Offset,
                                                                .x = ui::Mm{20},
                                                                .y = ui::Mm{45},
                                                                .width = ui::Mm{85},
                                                                .height = ui::Mm{45}});
    auto text = scene.backend().createText(region.get());
    text->setText("Top");
    scene.settle();
    QQuickItem const& frame = Scene::itemOf(*region);
    QPointF const at = Scene::itemOf(*text).mapToItem(&frame, QPointF{0, 0});
    CHECK(at.y() < frame.height() / 4);
}

// Mutation: a menu as tall as its entries (its last ones lie past the window's edge).
TEST_CASE("qt_quick input: a menu taller than the window scrolls to its last entry", "[qt_quick]") {
    Scene scene;
    auto menu = scene.backend().createMenu(nullptr, ui::MenuStyle::Button);
    menu->setTrigger({.label = "More"});
    std::vector<ui::MenuEntry> entries;
    entries.reserve(80);
    for (int at = 0; at < 80; ++at) {
        entries.push_back(ui::MenuEntry{.label = "Entry " + std::to_string(at)});
    }
    menu->setItems(entries);
    std::vector<std::size_t> activated;
    menu->setOnActivate([&activated](std::vector<std::size_t> path) { activated = std::move(path); });
    scene.settle();
    menu->focus();
    scene.key(Qt::Key_Return);
    for (int step = 1; step < 80; ++step) {
        scene.key(Qt::Key_Down);
    }
    QQuickItem const* const focused = scene.window().activeFocusItem();
    REQUIRE(focused != nullptr);
    scene.key(Qt::Key_Return);
    CHECK(activated == std::vector<std::size_t>{79});
}

// Mutation: the accessible value written to the control alone, whoever it belongs to.
TEST_CASE("qt_quick input: a value set by assistive technology is the user's, and a read-only slider takes none",
          "[qt_quick]") {
    Scene scene;
    auto slider = scene.backend().createSlider(nullptr);
    slider->setRange(0, 100, 1);
    slider->setValue(10);
    std::vector<std::int64_t> reported;
    slider->setOnChange([&reported](std::int64_t value) { reported.push_back(value); });
    scene.settle();
    QAccessibleInterface* const node = QAccessible::queryAccessibleInterface(&Scene::controlOf(*slider));
    REQUIRE(node != nullptr);
    REQUIRE(node->valueInterface() != nullptr);
    node->valueInterface()->setCurrentValue(40);
    scene.settle();
    REQUIRE_FALSE(reported.empty());
    CHECK(reported.back() == 40);
    slider->setValue(40);
    slider->setReadOnly(true);
    reported.clear();
    node->valueInterface()->setCurrentValue(60);
    scene.settle();
    CHECK(reported.empty());
    CHECK(node->valueInterface()->currentValue().toInt() == 40);
}

// Mutation: a widget offered itself as a drop target.
TEST_CASE("qt_quick input: a card let go over itself reports no drop", "[qt_quick]") {
    Scene scene;
    auto card = scene.backend().createPanel(nullptr);
    card->setLayout({.width = ui::Sizing::fixed(30), .height = ui::Sizing::fixed(6)});
    card->setDragKey(key("card"));
    int drops = 0;
    card->setDropTarget([](ui::Key const&) { return true; }, [&drops](ui::Key const&, ui::DropPosition) { ++drops; },
                        {});
    scene.settle();
    QPoint const from = Scene::centreOf(Scene::itemOf(*card));
    QTest::mousePress(&scene.window(), Qt::LeftButton, {}, from);
    for (int step = 1; step <= 6; ++step) {
        QTest::mouseMove(&scene.window(), from + QPoint{step * 10, 0});
    }
    QTest::mouseRelease(&scene.window(), Qt::LeftButton, {}, from + QPoint{60, 0});
    scene.settle();
    CHECK(drops == 0);
}

// Mutation: an empty state's text laid out on one line, past the panel's edge.
TEST_CASE("qt_quick input: an empty state's text wraps to its width", "[qt_quick]") {
    Scene scene;
    auto wide = scene.backend().createEmptyState(nullptr);
    auto narrow = scene.backend().createEmptyState(nullptr);
    for (auto* const state : {wide.get(), narrow.get()}) {
        state->setTitle("Nothing");
        state->setText("There is nothing here yet, so add the first sample of the day to begin.");
    }
    wide->setLayout({.width = ui::Sizing::fixed(80)});
    narrow->setLayout({.width = ui::Sizing::fixed(20)});
    scene.settle();
    CHECK(Scene::itemOf(*narrow).implicitHeight() > Scene::itemOf(*wide).implicitHeight());
}

// Mutation: a dialog shown for as long as it is open, whatever became of its container.
TEST_CASE("qt_quick input: an open dialog goes with its container and comes back with it", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto dialog = scene.backend().createDialog(column.get());
    auto button = scene.backend().createButton(dialog.get());
    button->setLabel("Inside");
    dialog->setOpen(true);
    scene.settle();
    REQUIRE(Scene::itemOf(*button).isVisible());
    column->setVisible(false);
    scene.settle();
    CHECK_FALSE(Scene::itemOf(*button).isVisible());
    column->setVisible(true);
    scene.settle();
    CHECK(Scene::itemOf(*button).isVisible());
}

// Mutations: a double click anywhere in a row opening it; a click on the select box counted as one on the row.
TEST_CASE("qt_quick input: a double click on a row's select box or on a button in it does not open the row",
          "[qt_quick]") {
    Scene scene;
    auto table = scene.backend().createTable(nullptr);
    table->setColumns({{.label = "Name", .width = ui::Sizing::fixed(12)}, {.label = "Do"}});
    table->setSelectionMode(ui::SelectionMode::Multiple);
    table->setSelectColumn(true);
    int opened = 0;
    table->setOnActivate([&opened](ui::Key const&) { ++opened; });
    auto row = scene.backend().createStack(table.get(), ui::Axis::Horizontal);
    table->setRowKey(*row, key("r"));
    auto name = scene.backend().createText(row.get());
    name->setText("Ann");
    auto button = scene.backend().createButton(row.get());
    button->setLabel("Go");
    int clicks = 0;
    button->setOnClick([&clicks] { ++clicks; });
    scene.settle();
    auto* const box = Scene::itemOf(*row).findChild<QQuickItem*>(QStringLiteral("selectBox"));
    REQUIRE(box != nullptr);
    scene.doubleClick(*box);
    CHECK(opened == 0);
    scene.doubleClick(Scene::itemOf(*button));
    CHECK(opened == 0);
    CHECK(clicks > 0);
    scene.doubleClick(Scene::itemOf(*name));
    CHECK(opened == 1);
}
