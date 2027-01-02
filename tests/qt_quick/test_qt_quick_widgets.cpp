// SPDX-License-Identifier: Apache-2.0
//
// The leaf and field widgets on the real Qt Quick engine: what each setter shows, what reaches each handler, and
// the rules of the backend contract the conformance probe cannot reach (docs/spec/ui/backend_contract.md, "What the
// probe cannot reach"): read-only fields of every kind, unreachable widgets, and controlled inputs other than a
// text field snapping back.

#include <QAccessible>
#include <QAccessibleInterface>
#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QImage>
#include <QList>
#include <QMessageLogContext>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QUrl>
#include <QVariant>
#include <QVariantList>
#include <QtLogging>
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <morph/qt_quick/theme.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/ui/backend.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/theme.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qt_quick/context.hpp"
#include "qt_quick/keys.hpp"
#include "qt_quick/kinds.hpp"
#include "qt_quick_harness.hpp"
#include "ui/chord_cases.hpp"

namespace ui = morph::ui;
namespace detail = morph::qt_quick::detail;
using morph::qt_quick::testing::Scene;

namespace {

detail::ItemBase& base(ui::Widget const& widget) {
    detail::ItemBase* const found = detail::baseOf(widget);
    REQUIRE(found != nullptr);
    return *found;
}

/// The first item named @p name under @p root, depth first: a popup's content sits under the window's overlay.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
QQuickItem* findNamed(QQuickItem& root, QString const& name) {
    for (QQuickItem* const child : root.childItems()) {
        if (child->objectName() == name) {
            return child;
        }
        if (QQuickItem* const found = findNamed(*child, name)) {
            return found;
        }
    }
    return nullptr;
}

}  // namespace

TEST_CASE("qt_quick widgets: a text shows its text in its role, and a button's click reaches its handler",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto text = scene.backend().createText(column.get());
    text->setText("Hello");
    text->setRole(ui::TextRole::Heading);
    auto button = scene.backend().createButton(column.get());
    button->setLabel("Go");
    int clicks = 0;
    button->setOnClick([&clicks] { ++clicks; });
    scene.settle();
    CHECK(Scene::itemOf(*text).property("text").toString() == QStringLiteral("Hello"));
    CHECK(Scene::itemOf(*text).property("role").toInt() == 2);
    CHECK(base(*button).shownText() == "Go");
    scene.click(Scene::itemOf(*button));
    CHECK(clicks == 1);
    // Enter on a focused button activates it too.
    button->focus();
    scene.key(Qt::Key_Return);
    CHECK(clicks == 2);
}

namespace {

// The leftmost and rightmost columns of @p item, in its own pixels, that differ from the colour at its top left
// corner; (-1, -1) when it draws nothing.
std::pair<int, int> inkColumns(Scene& scene, QQuickItem const& item) {
    QImage const image = scene.window().grabWindow();
    QPoint const corner = item.mapToScene(QPointF{0, 0}).toPoint();
    QColor const ground = image.pixelColor(corner.x(), corner.y());
    int left = -1;
    int right = -1;
    for (int x = 0; x < static_cast<int>(item.width()); ++x) {
        for (int y = 0; y < static_cast<int>(item.height()); ++y) {
            if (image.pixelColor(corner.x() + x, corner.y() + y) != ground) {
                left = left < 0 ? x : left;
                right = x;
                break;
            }
        }
    }
    return {left, right};
}

}  // namespace

// Mutation: drop `contentMinimumWidth` from MorphBadge (the column's minimum stays under the badge's width), or set
// `elideToWidth` whatever the container (the badge is cut in the narrow column).
TEST_CASE("qt_quick widgets: a badge outside a table keeps its natural width and raises its column's minimum",
          "[qt_quick][badge]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setLayout({.width = ui::Sizing::fixed(6)});
    auto badge = scene.backend().createBadge(column.get());
    badge->setText("Out of trend: \u22120.7 % vs. last 5 lots");
    scene.settle();
    QQuickItem const& badgeItem = Scene::itemOf(*badge);
    auto* const label = badgeItem.findChild<QQuickItem*>(QStringLiteral("label"));
    REQUIRE(label != nullptr);
    CHECK_FALSE(label->property("truncated").toBool());
    CHECK(badgeItem.width() >= badgeItem.property("naturalWidth").toReal() - 0.5);
    CHECK(Scene::itemOf(*column).property("contentMinimumWidth").toReal() >=
          badgeItem.property("naturalWidth").toReal());
}

// Mutation: leave `setAlign` out of TextImpl (the ink then ends near the text's own width, about 200 px in).
TEST_CASE("qt_quick widgets: a stretching text with an end alignment draws its line at the end of its width",
          "[qt_quick][align]") {
    Scene scene;
    auto row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    row->setLayout({.width = ui::Sizing::fixed(80)});
    auto note = scene.backend().createText(row.get());
    note->setText("Approving needs your signature");
    note->setLayout({.width = ui::Sizing::stretch()});
    note->setAlign(ui::TextAlign::End);
    scene.settle();
    QQuickItem& item = Scene::itemOf(*note);
    auto const [left, right] = inkColumns(scene, item);
    qreal const width = item.width();
    REQUIRE(left >= 0);
    CHECK(right >= width - 3);
    // The line is shorter than the width, so its ink starts well in from the start.
    CHECK(left > width / 4);
    CHECK(QQmlProperty(&item, QStringLiteral("textAlign")).read().toInt() == static_cast<int>(Qt::AlignRight));
    CHECK(QQmlProperty(&item, QStringLiteral("ownAlign")).read().toBool());
}

// Mutation: have MorphText mirror nothing (the line then ends at the right under a right-to-left layout).
TEST_CASE("qt_quick widgets: under a mirrored layout an end-aligned text starts at the left", "[qt_quick][align]") {
    Scene scene;
    auto row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    row->setLayout({.width = ui::Sizing::fixed(80)});
    auto note = scene.backend().createText(row.get());
    note->setText("Approving needs your signature");
    note->setLayout({.width = ui::Sizing::stretch()});
    note->setAlign(ui::TextAlign::End);
    scene.settle();
    QQuickItem& item = Scene::itemOf(*note);
    // The item mirrors, and so does what is inside it: the label reads the item's layout direction.
    QQmlContext* const context = QQmlEngine::contextForObject(&item);
    QQmlProperty const mirrored{&item, QStringLiteral("LayoutMirroring.enabled"), context};
    REQUIRE(mirrored.isValid());
    REQUIRE(mirrored.write(true));
    QQmlProperty const inherit{&item, QStringLiteral("LayoutMirroring.childrenInherit"), context};
    REQUIRE(inherit.isValid());
    REQUIRE(inherit.write(true));
    scene.settle();
    auto const [left, right] = inkColumns(scene, item);
    REQUIRE(left >= 0);
    CHECK(left <= 3);
    CHECK(right < item.width() * 3 / 4);
}

// Mutation: drop `captionWeight` from MorphButton's captionFont (the mono caption keeps the theme's button weight).
TEST_CASE("qt_quick widgets: a button's weight replaces the theme's for its caption", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const plain = scene.backend().createButton(column.get());
    plain->setLabel("A1");
    plain->setMono(true);
    plain->setSize(ui::ButtonSize::Small);
    auto const weighted = scene.backend().createButton(column.get());
    weighted->setLabel("A2");
    weighted->setMono(true);
    weighted->setSize(ui::ButtonSize::Small);
    weighted->setWeight(300);
    auto const normal = scene.backend().createButton(column.get());
    normal->setLabel("A3");
    normal->setWeight(300);
    scene.settle();
    auto const weightOf = [](ui::ButtonWidget& button) {
        return Scene::itemOf(button).property("captionFont").value<QFont>().weight();
    };
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    CHECK(static_cast<int>(weightOf(*plain)) == theme->property("buttonWeight").toInt());
    CHECK(static_cast<int>(weightOf(*weighted)) == 300);
    CHECK(static_cast<int>(weightOf(*normal)) == 300);
}

// Mutation: never ask C++ from the HoverHandler (hovers stays 0).
TEST_CASE("qt_quick widgets: the pointer coming to rest over a watched widget reaches its hover handler",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto watched = scene.backend().createButton(column.get());
    watched->setLabel("Watched");
    auto other = scene.backend().createButton(column.get());
    other->setLabel("Other");
    int hovers = 0;
    watched->setOnHover([&hovers] { ++hovers; });
    scene.settle();
    QTest::mouseMove(&scene.window(), Scene::centreOf(Scene::itemOf(*other)));
    scene.settle();
    CHECK(hovers == 0);
    QTest::mouseMove(&scene.window(), Scene::centreOf(Scene::itemOf(*watched)));
    scene.settle();
    CHECK(hovers == 1);
    watched->setOnHover({});
    QTest::mouseMove(&scene.window(), Scene::centreOf(Scene::itemOf(*other)));
    QTest::mouseMove(&scene.window(), Scene::centreOf(Scene::itemOf(*watched)));
    scene.settle();
    CHECK(hovers == 1);
}

namespace {

/// A value of forty characters, wider than any ten-unit input in any font.
constexpr char const* kLongValue = "Release, finished product of the batch 1";

/// The label an input draws its cut text in, the one named `elision`.
QQuickItem* elisionOf(QQuickItem& widget) { return widget.findChild<QQuickItem*>(QStringLiteral("elision")); }

/// Whether @p label is drawing the cut text.
bool isCut(QQuickItem const* label) {
    return label != nullptr && label->isVisible() && label->property("truncated").toBool();
}

/// Whether the TextField @p field draws its own text (an opaque colour) rather than leaving it to the elision.
bool drawsText(QQuickItem const& field) { return field.property("color").value<QColor>().alpha() > 0; }

}  // namespace

// Mutation: `shown` always false (no label, the field keeps its colour), or the label not truncated (a text that
// fits).
TEST_CASE("qt_quick widgets: an input without the focus marks a cut with an ellipsis, and the value is untouched",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    int changes = 0;
    input->setOnChange([&changes](std::string const&) { ++changes; });
    input->setLayout({.width = ui::Sizing::fixed(10), .height = {}});
    input->setReadOnly(true);
    input->setText(kLongValue);
    scene.settle();
    QQuickItem& widget = Scene::itemOf(*input);
    QQuickItem& field = Scene::controlOf(*input);
    QQuickItem const* const label = elisionOf(widget);
    REQUIRE(label != nullptr);
    CHECK(isCut(label));
    CHECK_FALSE(drawsText(field));
    CHECK(field.property("text").toString() == QString::fromLatin1(kLongValue));
    CHECK(widget.property("tooltipText").toString() == QString::fromLatin1(kLongValue));
    CHECK(base(*input).shownText() == kLongValue);
    CHECK(changes == 0);
    // The label is the editor's text box: the same left edge, width and line of text.
    CHECK(label->x() == Catch::Approx(field.property("leftPadding").toReal()).margin(0.5));
    CHECK(label->width() == Catch::Approx(field.width() - field.property("leftPadding").toReal() -
                                          field.property("rightPadding").toReal())
                                .margin(0.5));
    // Both draw the line of text at the same height: the editor's first character cell, in its text box (below the
    // top padding), starts where the label's text starts in the label.
    QRectF cell;
    REQUIRE(QMetaObject::invokeMethod(&field, "positionToRectangle", Q_RETURN_ARG(QRectF, cell), Q_ARG(int, 0)));
    CHECK(label->y() + ((label->height() - label->property("contentHeight").toReal()) / 2.0) ==
          Catch::Approx(field.property("topPadding").toReal() + cell.y()).margin(0.5));

    // An editable input without the focus is cut too; a short value, and a masked one, are not.
    auto editable = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    editable->setLayout({.width = ui::Sizing::fixed(10), .height = {}});
    editable->setText(kLongValue);
    auto shortValue = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    shortValue->setLayout({.width = ui::Sizing::fixed(10), .height = {}});
    shortValue->setText("short");
    auto password = scene.backend().createTextInput(column.get(), ui::TextInputMode::Password);
    password->setLayout({.width = ui::Sizing::fixed(10), .height = {}});
    password->setText(kLongValue);
    scene.settle();
    CHECK(isCut(elisionOf(Scene::itemOf(*editable))));
    CHECK_FALSE(isCut(elisionOf(Scene::itemOf(*shortValue))));
    CHECK(drawsText(Scene::controlOf(*shortValue)));
    CHECK_FALSE(isCut(elisionOf(Scene::itemOf(*password))));
    CHECK(drawsText(Scene::controlOf(*password)));
}

// Mutation: leave the focus term out of `shown` (the label stays over the editor), or never write the colour back.
TEST_CASE("qt_quick widgets: a focused input shows its editor, and the elided copy is never written into the value",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    auto other = scene.backend().createButton(column.get());
    std::vector<std::string> changes;
    input->setOnChange([&changes](std::string const& text) { changes.push_back(text); });
    input->setLayout({.width = ui::Sizing::fixed(10), .height = {}});
    input->setText(kLongValue);
    scene.settle();
    QQuickItem& widget = Scene::itemOf(*input);
    QQuickItem const& field = Scene::controlOf(*input);
    QQuickItem const* const label = elisionOf(widget);
    REQUIRE(label != nullptr);
    auto const textColor = widget.property("textColor").value<QColor>();
    for (int round = 0; round < 2; ++round) {
        CAPTURE(round);
        CHECK(isCut(label));
        scene.click(field);
        CHECK(field.hasActiveFocus());
        CHECK_FALSE(label->isVisible());
        CHECK(field.property("color").value<QColor>() == textColor);
        other->focus();
        scene.settle();
    }
    CHECK(isCut(label));
    CHECK(field.property("text").toString() == QString::fromLatin1(kLongValue));
    CHECK(changes.empty());
}

// Mutation: leave the selection term out of `shown` (the label draws under the selection a popup left behind).
TEST_CASE("qt_quick widgets: a selection that outlives the focus is drawn by the editor, not under the elided copy",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    input->setLayout({.width = ui::Sizing::fixed(10), .height = {}});
    input->setText(kLongValue);
    scene.settle();
    QQuickItem& widget = Scene::itemOf(*input);
    QQuickItem& field = Scene::controlOf(*input);
    QQuickItem const* const label = elisionOf(widget);
    REQUIRE(label != nullptr);
    scene.click(field);
    REQUIRE(QMetaObject::invokeMethod(&field, "select", Q_ARG(int, 3), Q_ARG(int, 20)));
    // A popup takes the focus and leaves the selection in place, as a context menu does.
    QQmlComponent component{&scene.engine()};
    component.setData("import QtQuick\nimport QtQuick.Controls\nPopup { focus: true; width: 40; height: 40 }", QUrl{});
    std::unique_ptr<QObject> popup{component.create()};
    REQUIRE(popup != nullptr);
    popup->setProperty("parent", QVariant::fromValue(scene.window().contentItem()));
    REQUIRE(QMetaObject::invokeMethod(popup.get(), "open"));
    scene.settle();
    REQUIRE_FALSE(field.hasActiveFocus());
    REQUIRE(field.property("selectionStart").toInt() != field.property("selectionEnd").toInt());
    CHECK_FALSE(label->isVisible());
    CHECK(field.property("color").value<QColor>() == widget.property("textColor").value<QColor>());
}

// Mutation: compare the text with the field's width instead of its text room (a value between the two is not cut).
TEST_CASE("qt_quick widgets: a value wider than the text room but narrower than the field is cut", "[qt_quick]") {
    Scene scene;
    // A wide inset, so the room is well under the field's width whatever the unit.
    ui::ThemeValues wide = ui::themeValues();
    wide.dimensions.insert_or_assign("input.paddingX", 14.0);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), wide).empty());
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    qreal const unit = theme->property("unitWidth").toReal();
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto probe = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    probe->setLayout({.width = ui::Sizing::fixed(80), .height = {}});
    probe->setText(kLongValue);
    scene.settle();
    qreal const contentWidth = Scene::controlOf(*probe).property("contentWidth").toReal();
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    input->setText(kLongValue);
    input->setLayout(
        {.width = ui::Sizing::fixed(static_cast<int>(std::lround((contentWidth + 14.0) / unit))), .height = {}});
    scene.settle();
    QQuickItem const& field = Scene::controlOf(*input);
    qreal const room =
        field.width() - field.property("leftPadding").toReal() - field.property("rightPadding").toReal();
    INFO("the text is " << contentWidth << " px in a room of " << room << " in a field of " << field.width());
    REQUIRE(room < contentWidth);
    REQUIRE(contentWidth < field.width());
    CHECK(isCut(elisionOf(Scene::itemOf(*input))));
}

// Mutation: leave the elision out of MorphDateTimeInput (the pattern is clipped with no mark).
TEST_CASE("qt_quick widgets: a date-time input too narrow for its text marks the cut", "[qt_quick]") {
    using namespace std::chrono;
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createDateTimeInput(column.get(), ui::DateMode::DateTime, 0);
    input->setLayout({.width = ui::Sizing::fixed(6), .height = {}});
    input->setValue(morph::time::Timestamp{
        morph::time::DateTime{year{2026}, month{10}, day{11}, hours{22}, minutes{30}, seconds{0}}});
    scene.settle();
    QQuickItem const& field = Scene::controlOf(*input);
    CHECK(isCut(elisionOf(Scene::itemOf(*input))));
    CHECK_FALSE(drawsText(field));
    CHECK(field.property("text").toString() == QStringLiteral("2026-10-11 22:30"));
    CHECK(Scene::itemOf(*input).property("tooltipText").toString() == QStringLiteral("2026-10-11 22:30"));
}

TEST_CASE("qt_quick widgets: typing into a text input reports each edit, Enter commits then submits", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    auto other = scene.backend().createButton(column.get());
    std::vector<std::string> log;
    input->setOnChange([&log](std::string const& text) { log.push_back("change " + text); });
    input->setOnCommit([&log](std::string const& text) { log.push_back("commit " + text); });
    input->setOnSubmit([&log](std::string const& text) { log.push_back("submit " + text); });
    input->setPlaceholder("Name");
    scene.settle();
    CHECK(Scene::itemOf(*input).property("placeholder").toString() == QStringLiteral("Name"));
    scene.click(Scene::controlOf(*input));
    scene.type(QStringLiteral("ab"));
    scene.key(Qt::Key_Return);
    CHECK(log == std::vector<std::string>{"change a", "change ab", "commit ab", "submit ab"});
    log.clear();
    // Focus leaving after an edit commits; leaving without one does not.
    scene.type(QStringLiteral("c"));
    other->focus();
    scene.settle();
    CHECK(log == std::vector<std::string>{"change abc", "commit abc"});
    log.clear();
    input->focus();
    other->focus();
    scene.settle();
    CHECK(log.empty());
}

// Mutations: only change the item's parent (the focus and the selection are gone); give the focus back without telling
// the field it is not left (it commits "abc").
TEST_CASE("qt_quick widgets: a field taken into another container goes on being edited", "[qt_quick]") {
    ui::TextInputMode const mode = GENERATE(ui::TextInputMode::SingleLine, ui::TextInputMode::Multiline);
    CAPTURE(static_cast<int>(mode));
    Scene scene;
    auto root = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto left = scene.backend().createStack(root.get(), ui::Axis::Vertical);
    auto scroll = scene.backend().createScroll(root.get(), ui::Axis::Vertical);
    auto right = scene.backend().createStack(scroll.get(), ui::Axis::Vertical);
    auto card = scene.backend().createStack(left.get(), ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(card.get(), mode);
    std::vector<std::string> commits;
    input->setOnCommit([&commits](std::string const& text) { commits.push_back(text); });
    scene.settle();
    input->focus();
    scene.type(QStringLiteral("abc"));
    QQuickItem& control = Scene::controlOf(*input);
    QMetaObject::invokeMethod(&control, "select", Q_ARG(int, 2), Q_ARG(int, 1));

    right->takeChild(*card, 0);
    scene.settle();
    CHECK(control.hasActiveFocus());
    CHECK(control.property("selectedText").toString() == QStringLiteral("b"));
    CHECK(control.property("cursorPosition").toInt() == 1);
    CHECK(commits.empty());
    scene.type(QStringLiteral("X"));
    left->takeChild(*card, 0);
    scene.settle();
    scene.type(QStringLiteral("Y"));
    CHECK(commits.empty());

    // Out of sight the focus cannot stay, and the field is left.
    scroll->setVisible(false);
    right->takeChild(*card, 0);
    scene.settle();
    CHECK(commits == std::vector<std::string>{"aXYc"});
}

// Mutation: never show the unit label (no visible `kg` inside the field).
TEST_CASE("qt_quick widgets: a text input draws its unit inside the field, and the text stops before it",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto plain = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    input->setUnit("kg");
    input->setDecimals(2);
    scene.settle();
    QQuickItem& control = Scene::controlOf(*input);
    QQuickItem const* unit = nullptr;
    for (QQuickItem const* const text : Scene::itemsOf(control, "QQuickText")) {
        if (text->isVisible() && text->property("text").toString() == QStringLiteral("kg")) {
            unit = text;
        }
    }
    REQUIRE(unit != nullptr);
    CHECK(Scene::itemOf(*input).property("decimals").toInt() == 2);
    // Inside the field, at its trailing edge, and the text's padding makes room for it.
    QPointF const at = unit->mapToItem(&control, QPointF{0, 0});
    CHECK(at.x() > control.width() / 2);
    CHECK(at.x() + unit->width() <= control.width());
    CHECK(control.property("rightPadding").toReal() >
          Scene::controlOf(*plain).property("rightPadding").toReal() + unit->width() - 1);
    input->setUnit("");
    scene.settle();
    CHECK_FALSE(unit->isVisible());
}

// Mutation: never show the icon (no visible leading image inside the field).
TEST_CASE("qt_quick widgets: a text input draws its icon inside the field, and the text starts after it",
          "[qt_quick]") {
    Scene scene;
    std::string const svg = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 8"><path d="M1 1l6 6"/></svg>)";
    CHECK(morph::qt_quick::applyBundleTheme(scene.engine(), {}, {{"search", svg}}).empty());
    auto plain = scene.backend().createTextInput(nullptr, ui::TextInputMode::SingleLine);
    auto input = scene.backend().createTextInput(nullptr, ui::TextInputMode::SingleLine);
    input->setIcon("search");
    scene.settle();
    QQuickItem const& control = Scene::controlOf(*input);
    auto const* const icon = control.findChild<QQuickItem*>(QStringLiteral("icon"));
    REQUIRE(icon != nullptr);
    CHECK(icon->isVisible());
    CHECK(control.property("leftPadding").toReal() >
          Scene::controlOf(*plain).property("leftPadding").toReal() + icon->width() - 1);
}

// A no-op: an input with no icon reserves no leading space and shows nothing where one would be.
TEST_CASE("qt_quick widgets: a text input with no icon reserves no leading space", "[qt_quick]") {
    Scene scene;
    auto plain = scene.backend().createTextInput(nullptr, ui::TextInputMode::SingleLine);
    scene.settle();
    QQuickItem const& control = Scene::controlOf(*plain);
    auto const* const icon = control.findChild<QQuickItem*>(QStringLiteral("icon"));
    REQUIRE(icon != nullptr);
    CHECK_FALSE(icon->isVisible());
}

TEST_CASE("qt_quick widgets: a setter writes the text without echoing it, and keeps the cursor on the shown text",
          "[qt_quick]") {
    Scene scene;
    auto input = scene.backend().createTextInput(nullptr, ui::TextInputMode::SingleLine);
    int changes = 0;
    input->setOnChange([&changes](std::string const&) { ++changes; });
    input->setText("héllo");
    scene.settle();
    auto& impl = dynamic_cast<detail::TextInputImpl&>(*input);
    CHECK(impl.shownText() == "héllo");
    impl.moveCursor(3);  // after "hé", two characters and three bytes
    CHECK(impl.cursor() == 3);
    input->setText("héllo");
    CHECK(impl.cursor() == 3);
    input->setText("other");
    CHECK(impl.shownText() == "other");
    CHECK(changes == 0);
}

// Mutations: compare the chord's spelling with `Escape` (`Esc` commits before its handler); leave the field out of
// what Esc gives up (hiding it, or moving the focus, commits); never end it (the field commits nothing any more).
TEST_CASE("qt_quick widgets: Esc commits nothing that is typed, whatever its handler does to the field",
          "[qt_quick]") {
    std::string const spelled = GENERATE("Esc", "Escape");
    ui::TextInputMode const mode = GENERATE(ui::TextInputMode::SingleLine, ui::TextInputMode::Multiline);
    CAPTURE(spelled, static_cast<int>(mode));
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), mode);
    auto other = scene.backend().createButton(column.get());
    std::vector<std::string> commits;
    input->setOnCommit([&commits](std::string const& text) { commits.push_back(text); });
    int pressed = 0;
    std::function<void()> then = [] {};
    column->setKeys({spelled, "F5"}, [&](std::string const& chord) {
        ++pressed;
        if (chord == spelled) {
            then();
        }
    });
    scene.settle();
    input->focus();
    scene.type(QStringLiteral("ab"));
    SECTION("the field stays, and is committed by the next chord") {
        scene.key(Qt::Key_Escape);
        scene.settle();
        CHECK(pressed == 1);
        CHECK(commits.empty());
        scene.key(Qt::Key_F5);
        CHECK(commits == std::vector<std::string>{"ab"});
    }
    SECTION("the handler hides the field") {
        then = [&] { input->setVisible(false); };
        scene.key(Qt::Key_Escape);
        scene.settle();
        CHECK(pressed == 1);
        CHECK(commits.empty());
    }
    SECTION("the handler hides what the field is in") {
        then = [&] { column->setVisible(false); };
        scene.key(Qt::Key_Escape);
        scene.settle();
        CHECK(commits.empty());
    }
    SECTION("the handler moves the focus, and the field commits once it was back") {
        then = [&] { other->focus(); };
        scene.key(Qt::Key_Escape);
        scene.settle();
        CHECK(commits.empty());
        input->focus();
        scene.settle();
        other->focus();
        scene.settle();
        CHECK(commits == std::vector<std::string>{"ab"});
    }
}

// Mutation (QML): let the popup close on Escape without the field inside giving up its edit.
TEST_CASE("qt_quick widgets: Esc closes a dialog over a field without committing it", "[qt_quick]") {
    Scene scene;
    auto dialog = scene.backend().createDialog(nullptr);
    auto input = scene.backend().createTextInput(dialog.get(), ui::TextInputMode::SingleLine);
    std::vector<std::string> commits;
    input->setOnCommit([&commits](std::string const& text) { commits.push_back(text); });
    int dismissed = 0;
    dialog->setOnDismiss([&dismissed] { ++dismissed; });
    dialog->setOpen(true);
    scene.settle();
    input->focus();
    scene.type(QStringLiteral("ab"));
    scene.key(Qt::Key_Escape);
    scene.settle();
    CHECK(dismissed == 1);
    CHECK(commits.empty());
}

TEST_CASE("qt_quick widgets: a password input masks, a multi-line input commits on focus leaving", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto password = scene.backend().createTextInput(column.get(), ui::TextInputMode::Password);
    auto area = scene.backend().createTextInput(column.get(), ui::TextInputMode::Multiline);
    auto other = scene.backend().createButton(column.get());
    std::vector<std::string> log;
    area->setOnChange([&log](std::string const& text) { log.push_back("change " + text); });
    area->setOnCommit([&log](std::string const& text) { log.push_back("commit " + text); });
    scene.settle();
    CHECK(Scene::itemOf(*password).property("password").toBool());
    area->setText("first");
    scene.settle();
    CHECK(log.empty());
    CHECK(base(*area).shownText() == "first");
    area->focus();
    scene.settle();
    dynamic_cast<detail::TextInputImpl&>(*area).moveCursor(5);
    scene.type(QStringLiteral("x"));
    other->focus();
    scene.settle();
    CHECK(log == std::vector<std::string>{"change firstx", "commit firstx"});
}

TEST_CASE("qt_quick widgets: a read-only text input takes no submit or commit", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    auto other = scene.backend().createButton(column.get());
    std::vector<std::string> log;
    input->setOnChange([&log](std::string const& text) { log.push_back("change " + text); });
    input->setOnCommit([&log](std::string const& text) { log.push_back("commit " + text); });
    input->setOnSubmit([&log](std::string const& text) { log.push_back("submit " + text); });
    input->setText("kept");
    input->setReadOnly(true);
    scene.settle();
    scene.click(Scene::controlOf(*input));
    CHECK(Scene::controlOf(*input).hasActiveFocus());
    scene.type(QStringLiteral("x"));
    scene.key(Qt::Key_Return);
    other->focus();
    scene.settle();
    CHECK(log.empty());
    CHECK(base(*input).shownText() == "kept");
}

TEST_CASE("qt_quick widgets: a check box toggles on a click, and a read-only one refuses", "[qt_quick]") {
    Scene scene;
    auto box = scene.backend().createCheckbox(nullptr);
    std::vector<bool> toggles;
    box->setOnToggle([&toggles](bool checked) { toggles.push_back(checked); });
    box->setLabel("Agree");
    scene.settle();
    auto& impl = dynamic_cast<detail::CheckboxImpl&>(*box);
    CHECK(impl.shownText() == "Agree");
    scene.click(Scene::controlOf(*box));
    CHECK(toggles == std::vector<bool>{true});
    CHECK(impl.checked());
    box->setChecked(false);
    CHECK_FALSE(impl.checked());
    CHECK(toggles.size() == 1);
    box->setReadOnly(true);
    scene.click(Scene::controlOf(*box));
    CHECK(toggles.size() == 1);
    CHECK_FALSE(impl.checked());
}

TEST_CASE(
    "qt_quick widgets: a select marks the requested key, reports the user's choice by key, and refuses when "
    "read-only",
    "[qt_quick]") {
    Scene scene;
    auto select = scene.backend().createSelect(nullptr, ui::SelectStyle::Dropdown);
    std::vector<ui::Key> chosen;
    select->setOnSelect([&chosen](ui::Key key) { chosen.push_back(std::move(key)); });
    std::int64_t const big = (std::int64_t{1} << 53) + 1;
    select->setOptions({{.key = big, .label = "Big"}, {.key = std::string{"b"}, .label = "Bee"}});
    select->setSelected(ui::Key{std::string{"b"}});
    scene.settle();
    auto& impl = dynamic_cast<detail::SelectImpl&>(*select);
    CHECK(impl.shownText() == "Bee");
    // The combo box's own activation path, as choosing an entry of its popup runs it.
    impl.call("choose", 0);
    scene.settle();
    REQUIRE(chosen.size() == 1);
    CHECK(chosen.at(0) == ui::Key{big});
    CHECK(impl.shownText() == "Big");
    select->setReadOnly(true);
    impl.call("choose", 1);
    scene.settle();
    CHECK(chosen.size() == 1);
    CHECK(impl.shownText() == "Big");
    // New options keep the request: it is marked wherever it now is.
    select->setOptions({{.key = std::string{"z"}, .label = "Zed"}, {.key = big, .label = "Big again"}});
    CHECK(impl.marked() == 1);
}

// Mutation: leave `searchLine.forceActiveFocus` out of the picker's `onOpened` -> what is typed goes nowhere.
TEST_CASE("qt_quick widgets: a searched select takes what is typed, marks it, and gives the focus back",
          "[qt_quick][select]") {
    Scene scene;
    auto select = scene.backend().createSelect(nullptr, ui::SelectStyle::Dropdown);
    std::vector<ui::Key> chosen;
    select->setSearch(ui::SelectSearch::Client);
    select->setOnSelect([&chosen](ui::Key key) { chosen.push_back(std::move(key)); });
    select->setAccessibleName("Tag");
    std::vector<ui::SelectOption> options;
    options.reserve(1000);
    for (std::int64_t at = 0; at < 1000; ++at) {
        options.push_back({.key = at, .label = "tag " + std::to_string(at), .group = "g", .detail = "<b>x</b>"});
    }
    select->setOptions(options);
    scene.settle();
    auto& impl = dynamic_cast<detail::SelectImpl&>(*select);
    QQuickItem& field = Scene::controlOf(*select);
    scene.click(field);
    REQUIRE(impl.read("listOpen").toBool());
    REQUIRE(QTest::qWaitFor([&] { return scene.window().activeFocusItem() != &field; }, 2000));
    CHECK(scene.window().activeFocusItem()->objectName() == QStringLiteral("search"));
    scene.enter(QStringLiteral("TAG 99"));
    scene.settle();
    CHECK(impl.list().listed() == 11);  // 99 and 990 to 999
    QVariantMap const first = impl.read("rows").toList().at(1).toMap();
    CHECK(first.value(QStringLiteral("labelRuns")).toList().at(0).toMap().value(QStringLiteral("strong")).toBool());
    CHECK(first.value(QStringLiteral("spoken")).toString() == QStringLiteral("tag 99, <b>x</b>, g"));
    scene.key(Qt::Key_Down);
    scene.key(Qt::Key_Return);
    scene.settle();
    CHECK(chosen == std::vector<ui::Key>{ui::Key{std::int64_t{990}}});
    CHECK_FALSE(impl.read("listOpen").toBool());
    CHECK(field.hasActiveFocus());
    CHECK(impl.shownText() == "tag 990");

    // Escape closes the list and chooses nothing; opening starts from an empty text.
    scene.key(Qt::Key_Down);
    scene.settle();
    REQUIRE(impl.read("listOpen").toBool());
    CHECK(impl.list().listed() == 1000);
    scene.key(Qt::Key_Escape);
    scene.settle();
    CHECK_FALSE(impl.read("listOpen").toBool());
    CHECK(field.hasActiveFocus());
    CHECK(chosen.size() == 1);

    select->setReadOnly(true);
    scene.click(field);
    CHECK_FALSE(impl.read("listOpen").toBool());
}

// Mutation: make the picker by `_list.rich()` alone in `showList` -> the list turns plain when the details go, and the
// focus with it.
TEST_CASE("qt_quick widgets: a select whose options get groups changes to the list that draws them, and stays so",
          "[qt_quick][select]") {
    Scene scene;
    auto select = scene.backend().createSelect(nullptr, ui::SelectStyle::Dropdown);
    select->setOptions({{.key = std::int64_t{1}, .label = "One"}});
    select->setSelected(ui::Key{std::int64_t{1}});
    scene.settle();
    auto& impl = dynamic_cast<detail::SelectImpl&>(*select);
    CHECK_FALSE(impl.read("rich").toBool());
    Scene::controlOf(*select).forceActiveFocus();
    select->setOptions({{.key = std::int64_t{1}, .label = "One", .group = "Numbers"},
                        {.key = std::int64_t{2}, .label = "Two", .group = "Numbers"}});
    scene.settle();
    CHECK(impl.read("rich").toBool());
    CHECK(impl.shownText() == "One");
    CHECK(Scene::controlOf(*select).hasActiveFocus());
    // Without a search line a letter goes to the option that starts with it.
    scene.key(Qt::Key_Space);
    scene.settle();
    REQUIRE(impl.read("listOpen").toBool());
    scene.enter(QStringLiteral("t"));
    CHECK(impl.read("highlightedRow").toInt() == 2);
    select->setOptions({{.key = std::int64_t{1}, .label = "Uno"}});
    scene.settle();
    CHECK(impl.read("rich").toBool());
    CHECK(impl.shownText() == "Uno");
}

// Mutation: drop MorphSelect's indicator: override -> the Basic style's stock arrow shows instead.
TEST_CASE("qt_quick widgets: a dropdown's indicator is themed, and flips with the popup", "[qt_quick]") {
    Scene scene;
    auto select = scene.backend().createSelect(nullptr, ui::SelectStyle::Dropdown);
    scene.settle();
    QQuickItem const& combo = Scene::controlOf(*select);
    auto* const indicator = combo.property("indicator").value<QQuickItem*>();
    REQUIRE(indicator != nullptr);
    CHECK(indicator->objectName() == QStringLiteral("indicator"));
}

// Mutation: drop MorphSelect's popup Connections -> opening reports nothing.
TEST_CASE("qt_quick widgets: a dropdown reports being opened, also with no options", "[qt_quick]") {
    Scene scene;
    auto select = scene.backend().createSelect(nullptr, ui::SelectStyle::Dropdown);
    int opened = 0;
    select->setOnOpen([&opened] { ++opened; });
    scene.settle();
    scene.click(Scene::controlOf(*select));
    CHECK(opened == 1);
}

TEST_CASE("qt_quick widgets: a radio select reports a click on an option", "[qt_quick]") {
    Scene scene;
    auto select = scene.backend().createSelect(nullptr, ui::SelectStyle::Radio);
    std::vector<ui::Key> chosen;
    select->setOnSelect([&chosen](ui::Key key) { chosen.push_back(std::move(key)); });
    select->setOptions({{.key = std::int64_t{1}, .label = "One"}, {.key = std::int64_t{2}, .label = "Two"}});
    scene.settle();
    QQuickItem& radios = Scene::controlOf(*select);
    QList<QQuickItem*> const buttons = Scene::itemsOf(radios, "QQuickRadioButton");
    REQUIRE(buttons.size() == 2);
    scene.click(*buttons.at(1));
    CHECK(chosen == std::vector<ui::Key>{ui::Key{std::int64_t{2}}});
}

// Mutation: compare the modifiers to none as they come (an arrow carrying the keypad flag, as every arrow does on
// macOS, chooses nothing).
TEST_CASE("qt_quick widgets: arrows carrying the keypad flag move a segmented select and a slider", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const select = scene.backend().createSelect(column.get(), ui::SelectStyle::Segmented);
    std::vector<ui::Key> chosen;
    select->setOnSelect([&chosen](ui::Key key) { chosen.push_back(std::move(key)); });
    select->setOptions({{.key = std::int64_t{1}, .label = "One"},
                        {.key = std::int64_t{2}, .label = "Two"},
                        {.key = std::int64_t{3}, .label = "Three"}});
    select->setSelected(std::int64_t{2});
    auto const slider = scene.backend().createSlider(column.get());
    std::vector<std::int64_t> values;
    slider->setOnChange([&values](std::int64_t value) { values.push_back(value); });
    slider->setRange(0, 10, 1);
    slider->setValue(4);
    scene.settle();
    select->focus();
    scene.key(Qt::Key_Right, Qt::KeypadModifier);
    scene.key(Qt::Key_Left, Qt::KeypadModifier);
    CHECK(chosen == std::vector<ui::Key>{ui::Key{std::int64_t{3}}, ui::Key{std::int64_t{2}}});
    // A real modifier is still not a plain arrow.
    scene.key(Qt::Key_Right, Qt::KeypadModifier | Qt::ControlModifier);
    CHECK(chosen.size() == 2);
    slider->focus();
    scene.key(Qt::Key_Right, Qt::KeypadModifier);
    CHECK(values == std::vector<std::int64_t>{5});
}

TEST_CASE("qt_quick widgets: a slider moves by keys and reports the value; a read-only one refuses", "[qt_quick]") {
    Scene scene;
    auto slider = scene.backend().createSlider(nullptr);
    std::vector<std::int64_t> values;
    slider->setOnChange([&values](std::int64_t value) { values.push_back(value); });
    slider->setRange(0, 10, 1);
    slider->setValue(4);
    scene.settle();
    auto& impl = dynamic_cast<detail::SliderImpl&>(*slider);
    CHECK(impl.value() == 4);
    slider->focus();
    scene.key(Qt::Key_Right);
    CHECK(values == std::vector<std::int64_t>{5});
    slider->setReadOnly(true);
    scene.key(Qt::Key_Right);
    CHECK(values.size() == 1);
    CHECK(impl.value() == 5);
}

// Mutation: give the text no room of its own (the track runs under it), or let the room follow the text down (the
// track grows under the pointer).
TEST_CASE("qt_quick widgets: a slider's value text has its own room beside the track", "[qt_quick]") {
    Scene scene;
    auto slider = scene.backend().createSlider(nullptr);
    slider->setRange(0, 4, 1);
    slider->setValue(1);
    scene.settle();
    auto& impl = dynamic_cast<detail::SliderImpl&>(*slider);
    QQuickItem const& control = Scene::controlOf(*slider);
    qreal const whole = control.width();
    CHECK(impl.shownText().empty());
    slider->setValueText("10.25 mL");
    scene.settle();
    auto const* const label = impl.item()->findChild<QQuickItem*>(QStringLiteral("valueText"));
    REQUIRE(label != nullptr);
    CHECK(impl.shownText() == "10.25 mL");
    CHECK_FALSE(label->property("truncated").toBool());
    qreal const track = control.width();
    CHECK(track < whole);
    CHECK(control.x() + track <= label->x());
    slider->setValueText("9 mL");
    scene.settle();
    CHECK(control.width() == track);
    // However long the text is, half the control stays a track.
    slider->setValueText(std::string(400, 'x'));
    scene.settle();
    CHECK(control.width() >= whole / 2);
    CHECK(label->property("truncated").toBool());
    slider->setValueText("");
    scene.settle();
    CHECK(impl.shownText().empty());
    CHECK(control.width() == whole);
}

TEST_CASE("qt_quick widgets: a slider commits a finished move, on a release or a key click", "[qt_quick]") {
    Scene scene;
    auto slider = scene.backend().createSlider(nullptr);
    std::vector<std::int64_t> changes;
    std::vector<std::int64_t> commits;
    slider->setOnChange([&changes](std::int64_t value) { changes.push_back(value); });
    slider->setOnCommit([&commits](std::int64_t value) { commits.push_back(value); });
    slider->setRange(0, 10, 1);
    slider->setValue(4);
    scene.settle();
    QQuickItem& control = Scene::controlOf(*slider);
    // The window point of @p value on the control's track.
    auto const at = [&control](qreal value) {
        qreal const from = control.property("from").toReal();
        qreal const to = control.property("to").toReal();
        qreal const left = control.property("leftPadding").toReal();
        qreal const available = control.property("availableWidth").toReal();
        return control.mapToScene(QPointF{left + (((value - from) / (to - from)) * available), control.height() / 2})
            .toPoint();
    };
    // A drag across two steps reports each change while the press lasts, and one commit on its release.
    QTest::mousePress(&scene.window(), Qt::LeftButton, {}, at(5));
    scene.settle();
    QTest::mouseMove(&scene.window(), at(6));
    scene.settle();
    QTest::mouseRelease(&scene.window(), Qt::LeftButton, {}, at(6));
    scene.settle();
    CHECK(changes == std::vector<std::int64_t>{5, 6});
    CHECK(commits == std::vector<std::int64_t>{6});
    // A key click is a press and a release: one change and one commit.
    slider->focus();
    scene.key(Qt::Key_Right);
    CHECK(changes == std::vector<std::int64_t>{5, 6, 7});
    CHECK(commits == std::vector<std::int64_t>{6, 7});
    // A read-only slider refuses the move, so it commits nothing either.
    slider->setReadOnly(true);
    QTest::mousePress(&scene.window(), Qt::LeftButton, {}, at(2));
    scene.settle();
    QTest::mouseMove(&scene.window(), at(3));
    scene.settle();
    QTest::mouseRelease(&scene.window(), Qt::LeftButton, {}, at(3));
    scene.settle();
    CHECK(changes == std::vector<std::int64_t>{5, 6, 7});
    CHECK(commits == std::vector<std::int64_t>{6, 7});
}

TEST_CASE("qt_quick widgets: a date-time input formats in its zone and parses what the user types", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::DateTime, 60);
    std::vector<std::optional<morph::time::Timestamp>> changes;
    input->setOnChange([&changes](std::optional<morph::time::Timestamp> value) { changes.push_back(value); });
    DateTime const instant{year{2026}, month{10}, day{11}, hours{22}, minutes{30}, seconds{0}};
    input->setValue(morph::time::Timestamp{instant});
    scene.settle();
    CHECK(base(*input).shownText() == "2026-10-11 23:30");
    scene.click(Scene::controlOf(*input));
    scene.key(Qt::Key_A, Qt::ControlModifier);
    scene.type(QStringLiteral("2026-10-12 01:15"));
    scene.key(Qt::Key_Return);
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.at(0).has_value());
    CHECK(changes.at(0)->value->toIso8601() == "2026-10-12T00:15:00.000Z");
    // Text that names no instant is no request: the field shows what it showed before, here the accepted edit.
    scene.key(Qt::Key_A, Qt::ControlModifier);
    scene.type(QStringLiteral("soon"));
    scene.key(Qt::Key_Return);
    CHECK(changes.size() == 1);
    CHECK(base(*input).shownText() == "2026-10-12 01:15");
    // A second unparseable edit in a row still shows the held value.
    scene.key(Qt::Key_A, Qt::ControlModifier);
    scene.type(QStringLiteral("later"));
    scene.key(Qt::Key_Return);
    CHECK(changes.size() == 1);
    CHECK(base(*input).shownText() == "2026-10-12 01:15");
    // An emptied field is a cleared value.
    scene.key(Qt::Key_A, Qt::ControlModifier);
    scene.key(Qt::Key_Delete);
    scene.key(Qt::Key_Return);
    REQUIRE(changes.size() == 2);
    CHECK_FALSE(changes.at(1).has_value());
    input->setValue(std::nullopt);
    CHECK(base(*input).shownText().empty());
}

// Mutation: add the time of day to the day in minutes (where those count in 32 bits the date reads as one in 1833).
TEST_CASE("qt_quick widgets: a date-time input reads the last year it writes", "[qt_quick]") {
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::DateTime, 60);
    std::vector<std::optional<morph::time::Timestamp>> changes;
    input->setOnChange([&changes](std::optional<morph::time::Timestamp> value) { changes.push_back(value); });
    scene.settle();
    scene.click(Scene::controlOf(*input));
    scene.type(QStringLiteral("9999-12-31 12:30"));
    scene.key(Qt::Key_Return);
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.at(0).has_value());
    CHECK(changes.at(0)->value->toIso8601() == "9999-12-31T11:30:00.000Z");
    CHECK(base(*input).shownText() == "9999-12-31 12:30");
}

TEST_CASE("qt_quick widgets: a date input offers a calendar unless it is read-only", "[qt_quick]") {
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::Date, 0);
    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    CHECK(button->isVisible());
    input->setReadOnly(true);
    scene.settle();
    CHECK_FALSE(button->isVisible());
}

TEST_CASE("qt_quick widgets: a calendar day reports the date once, and a later blur reports nothing", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createDateTimeInput(column.get(), ui::DateMode::Date, 0);
    auto other = scene.backend().createButton(column.get());
    std::vector<std::optional<morph::time::Timestamp>> changes;
    input->setOnChange([&changes](std::optional<morph::time::Timestamp> value) { changes.push_back(value); });
    DateTime const chosen{year{2026}, month{3}, day{15}, hours{0}, minutes{0}, seconds{0}};
    input->setValue(morph::time::Timestamp{chosen});
    scene.settle();

    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    scene.click(*button);
    auto const* const popup = scene.window().contentItem()->findChild<QObject*>(QStringLiteral("datePickerPopup"));
    REQUIRE(popup != nullptr);
    CHECK(popup->property("visible").toBool());
    QQuickItem const* const cell = findNamed(*scene.window().contentItem(), QStringLiteral("day_2026-2-20"));
    REQUIRE(cell != nullptr);
    scene.click(*cell);
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.at(0).has_value());
    CHECK(changes.at(0)->value->toIso8601() == "2026-03-20T00:00:00.000Z");
    CHECK(base(*input).shownText() == "2026-03-20");
    // The pick reported its own change: a blur afterwards reports nothing.
    scene.click(Scene::itemOf(*other));
    CHECK(changes.size() == 1);
}

TEST_CASE("qt_quick widgets: a calendar day keeps a date-time input's time of day in its zone", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::DateTime, 120);
    std::vector<std::optional<morph::time::Timestamp>> changes;
    input->setOnChange([&changes](std::optional<morph::time::Timestamp> value) { changes.push_back(value); });
    DateTime const instant{year{2026}, month{3}, day{15}, hours{12}, minutes{30}, seconds{0}};
    input->setValue(morph::time::Timestamp{instant});
    scene.settle();
    CHECK(base(*input).shownText() == "2026-03-15 14:30");

    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    scene.click(*button);
    QQuickItem const* const cell = findNamed(*scene.window().contentItem(), QStringLiteral("day_2026-2-20"));
    REQUIRE(cell != nullptr);
    scene.click(*cell);
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.at(0).has_value());
    CHECK(changes.at(0)->value->toIso8601() == "2026-03-20T12:30:00.000Z");
    CHECK(base(*input).shownText() == "2026-03-20 14:30");
}

// Mutation: place the popup by the field's scene position. The popup is placed in its parent's coordinates, so a
// scene position puts it off by the field's own offset.
TEST_CASE("qt_quick widgets: a calendar opens under its field, wherever the field sits", "[qt_quick]") {
    Scene scene;
    auto row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto before = scene.backend().createButton(row.get());
    before->setLabel("Before");
    auto input = scene.backend().createDateTimeInput(row.get(), ui::DateMode::Date, 0);
    scene.settle();

    QQuickItem const& field = Scene::itemOf(*input);
    REQUIRE(field.mapToScene(QPointF{0, 0}).x() > 0.0);  // the field sits right of another widget
    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    scene.click(*button);
    auto const* const popup = scene.window().contentItem()->findChild<QObject*>(QStringLiteral("datePickerPopup"));
    REQUIRE(popup != nullptr);
    REQUIRE(popup->property("visible").toBool());
    auto* const background = popup->property("background").value<QQuickItem*>();
    REQUIRE(background != nullptr);
    auto const check = [&] {
        QPointF const fieldBottomLeft = field.mapToScene(QPointF{0, field.height()});
        QPointF const topLeft = background->mapToScene(QPointF{0, 0});
        INFO("field bottom-left " << fieldBottomLeft.x() << "," << fieldBottomLeft.y() << ", popup top-left "
                                  << topLeft.x() << "," << topLeft.y());
        CHECK(std::abs(topLeft.y() - fieldBottomLeft.y()) <= 1.0);
        CHECK(std::abs(topLeft.x() - fieldBottomLeft.x()) <= 1.0);
    };
    check();
}

TEST_CASE("qt_quick widgets: a calendar opens on the field's month, not today's", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::Date, 0);
    QDate const expected = QDateTime::currentDateTimeUtc().date().addMonths(-2);
    DateTime const value{year{expected.year()},
                         month{static_cast<unsigned>(expected.month())},
                         day{static_cast<unsigned>(expected.day())},
                         hours{0},
                         minutes{0},
                         seconds{0}};
    input->setValue(morph::time::Timestamp{value});
    scene.settle();

    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    scene.click(*button);
    QQuickItem const* const grid = findNamed(*scene.window().contentItem(), QStringLiteral("datePickerGrid"));
    REQUIRE(grid != nullptr);
    CHECK(grid->property("year").toInt() == expected.year());
    CHECK(grid->property("month").toInt() == expected.month() - 1);
}

TEST_CASE("qt_quick widgets: an empty date input's calendar opens on today's month", "[qt_quick]") {
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::Date, 0);
    input->setValue(std::nullopt);
    scene.settle();

    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    scene.click(*button);
    QQuickItem const* const grid = findNamed(*scene.window().contentItem(), QStringLiteral("datePickerGrid"));
    REQUIRE(grid != nullptr);
    QDate const today = QDateTime::currentDateTimeUtc().date();
    CHECK(grid->property("year").toInt() == today.year());
    CHECK(grid->property("month").toInt() == today.month() - 1);
}

// Mutation: take the month name from Qt.locale() (a desktop in another language shows its own name).
TEST_CASE("qt_quick widgets: the date picker's month header is English whatever the system locale", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    // Restored on every exit, a failed REQUIRE included.
    struct DefaultLocale {
        QLocale previous;
        DefaultLocale() { QLocale::setDefault(QLocale(QLocale::German, QLocale::Germany)); }
        ~DefaultLocale() { QLocale::setDefault(previous); }
        DefaultLocale(DefaultLocale const&) = delete;
        DefaultLocale& operator=(DefaultLocale const&) = delete;
        DefaultLocale(DefaultLocale&&) = delete;
        DefaultLocale& operator=(DefaultLocale&&) = delete;
    } const german;
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::Date, 0);
    input->setValue(
        morph::time::Timestamp{DateTime{year{2026}, month{10}, day{15}, hours{0}, minutes{0}, seconds{0}}});
    scene.settle();
    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    scene.click(*button);
    QQuickItem const* const header = findNamed(*scene.window().contentItem(), QStringLiteral("datePickerMonth"));
    REQUIRE(header != nullptr);
    CHECK(header->property("text").toString() == QStringLiteral("October 2026"));
    // The week is the C locale's: English weekday names, Monday first.
    QQuickItem const* const grid = findNamed(*scene.window().contentItem(), QStringLiteral("datePickerGrid"));
    REQUIRE(grid != nullptr);
    QLocale const weekLocale = grid->property("locale").toLocale();
    CHECK(weekLocale.firstDayOfWeek() == Qt::Monday);
    CHECK(weekLocale.dayName(Qt::Monday) == QStringLiteral("Monday"));
}

// Mutation: leave the re-show out of DateTimeImpl::setPattern (the field keeps showing the old pattern's text).
TEST_CASE("qt_quick widgets: a date input shows its value again when the pattern changes", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::Date, 0);
    input->setValue(morph::time::Timestamp{DateTime{year{2026}, month{11}, day{9}, hours{0}, minutes{0}, seconds{0}}});
    scene.settle();
    auto const shown = [&input] { return detail::baseOf(*input)->shownText(); };
    CHECK(shown() == "2026-11-09");
    input->setPattern("dd.MM.yyyy");
    scene.settle();
    CHECK(shown() == "09.11.2026");
    input->setPattern("");
    scene.settle();
    CHECK(shown() == "2026-11-09");
}

TEST_CASE("qt_quick widgets: dates format and parse in a display zone", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    DateTime const midnight{year{2026}, month{1}, day{1}, hours{0}, minutes{0}, seconds{0}};
    CHECK(detail::formatDateTime(midnight, ui::DateMode::Date, -60) == QStringLiteral("2025-12-31"));
    auto const parsed = detail::parseDateTime(QStringLiteral("2025-12-31"), ui::DateMode::Date, -60);
    REQUIRE(parsed.has_value());
    CHECK(parsed->toIso8601() == "2025-12-31T01:00:00.000Z");
    CHECK_FALSE(detail::parseDateTime(QStringLiteral("2026-02-30"), ui::DateMode::Date, 0).has_value());
    CHECK_FALSE(detail::parseDateTime(QStringLiteral("2026-02-03 24:00"), ui::DateMode::DateTime, 0).has_value());
    CHECK_FALSE(detail::parseDateTime(QStringLiteral("2026-02-03"), ui::DateMode::DateTime, 0).has_value());
}

TEST_CASE("qt_quick widgets: a file picker shows its path and reports a pick; a read-only one refuses", "[qt_quick]") {
    Scene scene;
    auto picker = scene.backend().createFilePicker(nullptr, ui::FilePickerMode::Save);
    std::vector<std::string> picked;
    picker->setOnPicked([&picked](std::string const& path) { picked.push_back(path); });
    picker->setPath("/tmp/a.csv");
    scene.settle();
    CHECK(Scene::itemOf(*picker).property("save").toBool());
    CHECK(base(*picker).shownText() == "/tmp/a.csv");
    base(*picker).call("pick", QStringLiteral("file:///tmp/b.csv"));
    CHECK(picked == std::vector<std::string>{"/tmp/b.csv"});
    CHECK(base(*picker).shownText() == "/tmp/b.csv");
    picker->setReadOnly(true);
    base(*picker).call("pick", QStringLiteral("file:///tmp/c.csv"));
    CHECK(picked.size() == 1);
}

namespace {

/// Every item under @p root, by the visual tree, whose object name is @p name: a repeater's delegates are children of
/// the item they are laid out in, not QObject children of it.
QList<QQuickItem*> itemsNamed(QQuickItem const& root, QString const& name) {
    QList<QQuickItem*> found;
    QList<QQuickItem*> pending = root.childItems();
    while (!pending.isEmpty()) {
        QQuickItem* const item = pending.takeFirst();
        if (item->objectName() == name) {
            found.append(item);
        }
        pending.append(item->childItems());
    }
    return found;
}

}  // namespace

TEST_CASE("qt_quick widgets: a colour input shows its value and swatches and reports a typed colour",
          "[qt_quick][color]") {
    Scene scene;
    auto input = scene.backend().createColorInput(nullptr);
    std::vector<std::string> events;
    input->setOnChange([&events](std::string const& colour) { events.push_back("change " + colour); });
    input->setOnCommit([&events](std::string const& colour) { events.push_back("commit " + colour); });
    input->setSwatches({{.color = "#ff0000", .label = "Red"}, {.color = "#00ff00", .label = ""}});
    input->setValue("#336699");
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*input);
    CHECK(base(*input).shownText() == "#336699");
    CHECK(events.empty());
    auto const swatches = itemsNamed(item, QStringLiteral("swatch"));
    REQUIRE(swatches.size() == 2);
    auto const previews = itemsNamed(item, QStringLiteral("preview"));
    REQUIRE(previews.size() == 1);
    QQuickItem const* const preview = previews.front();
    CHECK(preview->property("color").value<QColor>().name() == QStringLiteral("#336699"));

    base(*input).call("fire", QStringLiteral("edit"), QVariant{QStringLiteral("FF8800")});
    CHECK(events == std::vector<std::string>{"change #ff8800", "commit #ff8800"});
    CHECK(base(*input).shownText() == "#ff8800");
    CHECK(preview->property("color").value<QColor>().name() == QStringLiteral("#ff8800"));
}

TEST_CASE("qt_quick widgets: a colour input refuses text that is not a colour and a swatch reports its colour",
          "[qt_quick][color]") {
    Scene scene;
    auto input = scene.backend().createColorInput(nullptr);
    std::vector<std::string> events;
    input->setOnChange([&events](std::string colour) { events.push_back(std::move(colour)); });
    input->setSwatches({{.color = "#ff0000", .label = "Red"}});
    input->setValue("#336699");
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*input);
    // The relay takes the same event name the QML fires.
    base(*input).call("pickSwatch", QStringLiteral("#ff0000"));
    CHECK(events == std::vector<std::string>{"#ff0000"});
    CHECK(base(*input).shownText() == "#ff0000");
    CHECK(item.property("refusal").toString().isEmpty());

    base(*input).call("fire", QStringLiteral("edit"), QVariant{QStringLiteral("#12")});
    // It reads as the field's own message.
    auto const refusals = itemsNamed(item, QStringLiteral("messages"));
    REQUIRE(refusals.size() == 1);
    QQuickItem const* const refusal = refusals.front();
    CHECK(refusal->property("text").toString() == QStringLiteral("not a colour: `#12`"));
    CHECK(events.size() == 1);
    CHECK(item.property("refusal").toString() == QStringLiteral("not a colour: `#12`"));
    CHECK(refusal->isVisible());
    CHECK(base(*input).shownText() == "#ff0000");

    // A value the application shows replaces the refusal, and a read-only input takes no swatch.
    input->setValue("#00ff00");
    CHECK(item.property("refusal").toString().isEmpty());
    input->setReadOnly(true);
    base(*input).call("pickSwatch", QStringLiteral("#ff0000"));
    CHECK(events.size() == 1);
}

namespace {

/// A PNG of @p width by @p height pixels, as the bytes a picture's source carries.
std::string pngBytes(int width, int height) {
    QImage picture{width, height, QImage::Format_RGB32};
    picture.fill(QColor{QStringLiteral("#336699")});
    QByteArray bytes;
    QBuffer buffer{&bytes};
    buffer.open(QIODevice::WriteOnly);
    picture.save(&buffer, "PNG");
    return std::string{bytes.constData(), static_cast<std::size_t>(bytes.size())};
}

}  // namespace

TEST_CASE("qt_quick widgets: an image shows its text alternative while it loads and when it fails, then the picture",
          "[qt_quick][image]") {
    Scene scene;
    auto image = scene.backend().createImage(nullptr);
    image->setAlt("Page 1");
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*image);
    auto const alt = itemsNamed(item, QStringLiteral("alt"));
    REQUIRE(alt.size() == 1);
    CHECK(alt.front()->isVisible());
    CHECK(alt.front()->property("text").toString() == QStringLiteral("Page 1"));
    CHECK(base(*image).shownText() == "Page 1");

    image->setSource({.state = ui::ImageSource::State::Failed, .reason = "not found"});
    scene.settle();
    CHECK(alt.front()->isVisible());
    CHECK(alt.front()->property("text").toString() == QStringLiteral("Page 1 (not found)"));

    std::string const png = pngBytes(40, 20);
    image->setSource({.state = ui::ImageSource::State::Ready, .bytes = ui::imageBytes(png), .mediaType = "image/png"});
    // Qt Quick decodes off the main thread: the picture is shown once it has arrived.
    auto const pictures = itemsNamed(item, QStringLiteral("picture"));
    REQUIRE(pictures.size() == 1);
    REQUIRE(QTest::qWaitFor([&] { return item.property("shown").toBool(); }, 5000));
    CHECK_FALSE(alt.front()->isVisible());
    CHECK(item.property("naturalWidth").toDouble() == 40.0);
    CHECK(item.property("naturalHeight").toDouble() == 20.0);
}

TEST_CASE("qt_quick widgets: a drop target draws an insertion line on the edge across its list's axis",
          "[qt_quick][drop]") {
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a test helper; a swapped card and target fails the case's own assertion
    auto const dragOver = [](Scene& scene, QQuickItem const& card, QQuickItem const& target, QPointF inTarget) {
        QPoint const start = Scene::centreOf(card);
        QPoint const end = target.mapToScene(inTarget).toPoint();
        QTest::mousePress(&scene.window(), Qt::LeftButton, {}, start);
        for (int step = 1; step <= 10; ++step) {
            QTest::mouseMove(&scene.window(), start + ((end - start) * step / 10));
        }
        scene.settle();
    };
    auto const line = [](QQuickItem const& item) {
        auto const found = itemsNamed(item, QStringLiteral("dropLine"));
        REQUIRE(found.size() == 1);
        return found.front();
    };
    for (ui::Axis const axis : {ui::Axis::Vertical, ui::Axis::Horizontal}) {
        Scene scene;
        auto list = scene.backend().createStack(nullptr, axis);
        auto card = scene.backend().createText(list.get());
        card->setText("card");
        card->setDragKey(ui::Key{std::int64_t{1}});
        auto target = scene.backend().createPanel(list.get());
        target->setLayout({.width = ui::Sizing::fixed(30), .height = ui::Sizing::fixed(8)});
        std::vector<ui::DropPosition> landed;
        target->setDropTarget([](ui::Key const&) { return true; },
                              [&landed](ui::Key const&, ui::DropPosition position) { landed.push_back(position); },
                              ui::DropPositions{.before = true, .after = true, .into = false});
        scene.settle();
        QQuickItem const& targetItem = Scene::itemOf(*target);
        bool const along = axis == ui::Axis::Horizontal;
        CHECK(targetItem.property("listAxis").toInt() == (along ? 1 : 0));
        QPointF const leading = along ? QPointF{targetItem.width() * 0.1, targetItem.height() / 2}
                                      : QPointF{targetItem.width() / 2, targetItem.height() * 0.1};
        QPointF const trailing = along ? QPointF{targetItem.width() * 0.9, targetItem.height() / 2}
                                       : QPointF{targetItem.width() / 2, targetItem.height() * 0.9};
        dragOver(scene, Scene::itemOf(*card), targetItem, leading);
        QQuickItem const* const drawn = line(targetItem);
        CHECK(drawn->isVisible());
        CHECK(drawn->x() == 0.0);
        CHECK(drawn->y() == 0.0);
        // Across the axis: a line down a row's edge, or along a column's.
        CHECK((along ? drawn->height() == targetItem.height() : drawn->width() == targetItem.width()));
        CHECK(targetItem.property("dropPosition").toString() == QStringLiteral("before"));
        QTest::mouseMove(&scene.window(), targetItem.mapToScene(trailing).toPoint());
        scene.settle();
        CHECK(targetItem.property("dropPosition").toString() == QStringLiteral("after"));
        CHECK((along ? line(targetItem)->x() > 0.0 : line(targetItem)->y() > 0.0));
        QTest::mouseRelease(&scene.window(), Qt::LeftButton, {}, targetItem.mapToScene(trailing).toPoint());
        scene.settle();
        CHECK(landed == std::vector<ui::DropPosition>{ui::DropPosition::After});
    }
}

// Mutation: declare the drag source, the drop area or a surface in MorphWidget itself -> every widget carries it.
TEST_CASE("qt_quick widgets: a widget carries no item for a drag, a drop or a surface it does not have",
          "[qt_quick][items]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto spacer = scene.backend().createSpacer(column.get());
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*spacer);
    CHECK(item.childItems().isEmpty());

    spacer->setSurface("bar");
    scene.settle();
    CHECK(item.childItems().size() == 1);
    spacer->setSurface("card");
    scene.settle();
    REQUIRE(item.childItems().size() == 2);
    for (QQuickItem const* const drawn : item.childItems()) {
        CHECK(drawn->isVisible());
        CHECK(drawn->z() <= -1);
    }
    // Each is made once and hidden after, so a surface that comes and goes adds nothing.
    spacer->setSurface("");
    scene.settle();
    for (QQuickItem const* const drawn : item.childItems()) {
        CHECK_FALSE(drawn->isVisible());
    }
    spacer->setSurface("card");
    scene.settle();
    CHECK(item.childItems().size() == 2);

    spacer->setDragKey(ui::Key{std::int64_t{1}});
    scene.settle();
    CHECK(item.childItems().size() == 3);
    CHECK(itemsNamed(item, QStringLiteral("dropLine")).isEmpty());
    spacer->setDropTarget([](ui::Key const&) { return true; }, [](ui::Key const&, ui::DropPosition) {},
                          ui::DropPositions{.before = true, .after = true, .into = true});
    scene.settle();
    CHECK(itemsNamed(item, QStringLiteral("dropLine")).size() == 1);
}

// Mutation: stack a tree's rows level with the surface -> the surface, made after them, covers the selection.
TEST_CASE("qt_quick widgets: a surface a tree is given after its rows is drawn under what marks them", "[qt_quick]") {
    Scene scene;
    auto tree = scene.backend().createTree(nullptr);
    auto label = scene.backend().createText(tree.get());
    label->setText("one");
    tree->setRows({{.key = ui::Key{std::int64_t{1}}, .depth = 0, .hasChildren = true, .expanded = true}});
    scene.settle();
    tree->setSurface("card");
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*tree);
    auto const marks = itemsNamed(item, QStringLiteral("disclosure"));
    REQUIRE(marks.size() == 1);
    QQuickItem const* row = marks.front();
    while (row->parentItem() != &item) {
        row = row->parentItem();
    }
    auto const* const surface = item.property("surfaceItem").value<QQuickItem*>();
    REQUIRE(surface != nullptr);
    CHECK(surface->isVisible());
    CHECK(surface->z() < row->z());
}

// Mutation: leave MorphWidget's drop area at the stacking order of the content -> the outer target, made last, takes
// the drop.
TEST_CASE("qt_quick widgets: a drop on a target inside another is the inner one's, whichever took drops first",
          "[qt_quick][drop]") {
    bool const outerLast = GENERATE(true, false);
    CAPTURE(outerLast);
    Scene scene;
    auto list = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto card = scene.backend().createText(list.get());
    card->setText("card");
    card->setDragKey(ui::Key{std::int64_t{1}});
    auto outer = scene.backend().createPanel(list.get());
    outer->setLayout({.width = ui::Sizing::fixed(40), .height = ui::Sizing::fixed(16)});
    auto inner = scene.backend().createPanel(outer.get());
    inner->setLayout({.width = ui::Sizing::fixed(20), .height = ui::Sizing::fixed(6)});
    std::vector<std::string> landed;
    auto const takeDrops = [&landed](ui::Widget& widget, std::string const& name) {
        widget.setDropTarget([](ui::Key const&) { return true; },
                             [&landed, name](ui::Key const&, ui::DropPosition) { landed.push_back(name); },
                             ui::DropPositions{.before = false, .after = false, .into = true});
    };
    if (outerLast) {
        takeDrops(*inner, "inner");
        takeDrops(*outer, "outer");
    } else {
        takeDrops(*outer, "outer");
        takeDrops(*inner, "inner");
    }
    scene.settle();
    QPoint const start = Scene::centreOf(Scene::itemOf(*card));
    QPoint const end = Scene::centreOf(Scene::itemOf(*inner));
    QTest::mousePress(&scene.window(), Qt::LeftButton, {}, start);
    for (int step = 1; step <= 10; ++step) {
        QTest::mouseMove(&scene.window(), start + ((end - start) * step / 10));
    }
    scene.settle();
    QTest::mouseRelease(&scene.window(), Qt::LeftButton, {}, end);
    scene.settle();
    CHECK(landed == std::vector<std::string>{"inner"});
}

// Mutation: give the popup's repeater the entries from the start, or the bar's one a button-style menu's entries.
TEST_CASE("qt_quick menu: a menu makes its popup's entries when it first opens, and a button-style one makes no bar",
          "[qt_quick][items]") {
    Scene scene;
    auto menu = scene.backend().createMenu(nullptr, ui::MenuStyle::Button);
    menu->setTrigger({.label = "More"});
    auto const entries = [](int count) {
        std::vector<ui::MenuEntry> out;
        out.reserve(static_cast<std::size_t>(count));
        for (int index = 0; index < count; ++index) {
            out.push_back({.label = "Entry " + std::to_string(index)});
        }
        return out;
    };
    menu->setItems(entries(20));
    scene.settle();
    QQuickItem& item = Scene::itemOf(*menu);
    auto const made = [&item] {
        qsizetype count = 0;
        for (QObject const* const child : item.findChildren<QObject*>()) {
            if (child->inherits("QQuickPopup")) {
                if (auto* const content = child->property("contentItem").value<QQuickItem*>()) {
                    count += Scene::itemsOf(*content, "QQuickItemDelegate").size();
                }
            }
        }
        return count;
    };
    CHECK(made() == 0);
    CHECK(Scene::itemsOf(item, "QQuickToolButton").isEmpty());

    scene.click(item);
    CHECK(made() == 20);
    // Once it has opened, the entries follow what the menu is given.
    menu->setItems(entries(3));
    scene.settle();
    CHECK(made() == 3);
}

TEST_CASE("qt_quick widgets: a tree indents each row's content by its depth and draws a mark for a row with children",
          "[qt_quick][tree]") {
    Scene scene;
    auto tree = scene.backend().createTree(nullptr);
    std::vector<std::unique_ptr<ui::TextWidget>> labels;
    for (std::string const text : {"one", "two", "three"}) {
        labels.push_back(scene.backend().createText(tree.get()));
        labels.back()->setText(text);
    }
    tree->setRows({{.key = ui::Key{std::int64_t{1}}, .depth = 0, .hasChildren = true, .expanded = true},
                   {.key = ui::Key{std::int64_t{2}}, .depth = 1, .hasChildren = false, .expanded = false},
                   {.key = ui::Key{std::int64_t{3}}, .depth = 0, .hasChildren = true, .expanded = false}});
    scene.settle();
    CHECK(base(*labels.at(0)).item()->property("treeDepth").toInt() == 0);
    CHECK(base(*labels.at(1)).item()->property("treeDepth").toInt() == 1);
    QQuickItem const& item = Scene::itemOf(*tree);
    auto const marks = itemsNamed(item, QStringLiteral("disclosure"));
    REQUIRE(marks.size() == 3);
    CHECK(marks.at(0)->property("text").toString() == QString::fromUtf8("\xe2\x96\xbe"));
    CHECK(marks.at(1)->property("text").toString().isEmpty());
    CHECK(marks.at(2)->property("text").toString() == QString::fromUtf8("\xe2\x96\xb8"));
    // The second row's content is further right than the first's.
    CHECK(base(*labels.at(1)).item()->x() > base(*labels.at(0)).item()->x());
}

TEST_CASE("qt_quick widgets: a tree's rows keep their depth when children are appended, moved and removed",
          "[qt_quick][tree]") {
    auto const depthOf = [](ui::TextWidget& label) { return base(label).item()->property("treeDepth").toInt(); };
    auto const rowsOf = [](std::vector<int> const& depths) {
        std::vector<ui::TreeRow> rows;
        rows.reserve(depths.size());
        for (std::size_t at = 0; at < depths.size(); ++at) {
            rows.push_back({.key = ui::Key{static_cast<std::int64_t>(at)},
                            .depth = depths.at(at),
                            .hasChildren = false,
                            .expanded = false});
        }
        return rows;
    };
    for (bool const rowsFirst : {true, false}) {
        Scene scene;
        auto tree = scene.backend().createTree(nullptr);
        auto first = scene.backend().createText(tree.get());
        auto last = scene.backend().createText(tree.get());
        tree->setRows(rowsOf({0, 0}));
        // An expand: the new row is appended, then moved into its place, and the rows say so before or after.
        auto inserted = scene.backend().createText(tree.get());
        if (rowsFirst) {
            tree->setRows(rowsOf({0, 1, 0}));
            tree->moveChild(*inserted, 1);
        } else {
            tree->moveChild(*inserted, 1);
            tree->setRows(rowsOf({0, 1, 0}));
        }
        scene.settle();
        CHECK(depthOf(*first) == 0);
        CHECK(depthOf(*inserted) == 1);
        CHECK(depthOf(*last) == 0);
        // A move: the row that was last goes to the front and takes the first row's depth.
        tree->moveChild(*last, 0);
        scene.settle();
        CHECK(depthOf(*last) == 0);
        CHECK(depthOf(*first) == 1);
        CHECK(depthOf(*inserted) == 0);
        // A removal: the rows left take the depths of their places.
        first.reset();
        tree->setRows(rowsOf({0, 1}));
        scene.settle();
        CHECK(depthOf(*last) == 0);
        CHECK(depthOf(*inserted) == 1);
    }
}

TEST_CASE("qt_quick widgets: a press on a tree's mark reports a toggle, a key on the focused tree reports its step",
          "[qt_quick][tree]") {
    Scene scene;
    auto tree = scene.backend().createTree(nullptr);
    std::vector<std::unique_ptr<ui::TextWidget>> labels;
    for (std::string const text : {"one", "two"}) {
        labels.push_back(scene.backend().createText(tree.get()));
        labels.back()->setText(text);
    }
    tree->setRows({{.key = ui::Key{std::int64_t{1}}, .depth = 0, .hasChildren = true, .expanded = false},
                   {.key = ui::Key{std::int64_t{2}}, .depth = 0, .hasChildren = false, .expanded = false}});
    std::vector<std::string> events;
    tree->setOnToggle([&](ui::Key const& key, bool open) {
        events.push_back("toggle " + std::to_string(std::get<std::int64_t>(key)) + (open ? " open" : " closed"));
    });
    tree->setOnSelect(
        [&](ui::Key const& key) { events.push_back("select " + std::to_string(std::get<std::int64_t>(key))); });
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*tree);
    auto const marks = itemsNamed(item, QStringLiteral("disclosure"));
    REQUIRE(marks.size() == 2);
    scene.click(*marks.at(0));
    CHECK(events == std::vector<std::string>{"toggle 1 open"});
    events.clear();
    base(*tree).takeFocus();
    scene.settle();
    scene.key(Qt::Key_Down);
    scene.key(Qt::Key_Return);
    CHECK(events == std::vector<std::string>{"select 2"});
    CHECK(item.property("focusedIndex").toInt() == 1);
}

TEST_CASE("qt_quick widgets: a picture of more than 64 megapixels is shown as failed with its size",
          "[qt_quick][image]") {
    Scene scene;
    auto image = scene.backend().createImage(nullptr);
    image->setAlt("Huge");
    // A PNG header that announces 10000 x 7000 pixels is enough: the size is read before any pixel is decoded.
    QImage const tiny{1, 1, QImage::Format_RGB32};
    QByteArray bytes;
    QBuffer buffer{&bytes};
    buffer.open(QIODevice::WriteOnly);
    tiny.save(&buffer, "PNG");
    auto const patch = [&bytes](qsizetype at, quint32 value) {
        for (int shift = 0; shift < 4; ++shift) {
            bytes[at + shift] = static_cast<char>((value >> static_cast<unsigned>(24 - (8 * shift))) & 0xFFU);
        }
    };
    patch(16, 10000);
    patch(20, 7000);
    // The header's checksum covers the chunk's type and data (bytes 12 to 28), so it is written again.
    quint32 checksum = 0xFFFFFFFFU;
    for (qsizetype at = 12; at < 29; ++at) {
        checksum ^= static_cast<quint8>(bytes.at(at));
        for (int bit = 0; bit < 8; ++bit) {
            checksum = (checksum >> 1U) ^ ((checksum & 1U) != 0 ? 0xEDB88320U : 0U);
        }
    }
    patch(29, ~checksum);
    image->setSource({
        .state = ui::ImageSource::State::Ready,
        .bytes = ui::imageBytes(std::string{bytes.constData(), static_cast<std::size_t>(bytes.size())}),
        .mediaType = "image/png",
    });
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*image);
    CHECK(item.property("phase").toString() == QStringLiteral("failed"));
    CHECK(item.property("failure").toString().contains(QStringLiteral("10000 x 7000")));
    CHECK_FALSE(item.property("shown").toBool());
}

TEST_CASE(
    "qt_quick widgets: a press on a picture reports the region it hits, else the click; a focused region reports "
    "on Enter",
    "[qt_quick][image]") {
    Scene scene;
    auto image = scene.backend().createImage(nullptr);
    std::vector<std::string> events;
    image->setOnRegion([&events](std::string const& regionId) { events.push_back("region " + regionId); });
    image->setOnClick([&events] { events.emplace_back("click"); });
    image->setRegions({
        {.id = "a", .x = 0, .y = 0, .width = 10, .height = 10, .label = "Alpha"},
        {.id = "b", .x = 5, .y = 5, .width = 10, .height = 10},
    });
    image->setSelectedRegion("b");
    image->setSource(
        {.state = ui::ImageSource::State::Ready, .bytes = ui::imageBytes(pngBytes(40, 20)), .mediaType = "image/png"});
    scene.settle();
    QQuickItem& item = Scene::itemOf(*image);
    REQUIRE(QTest::qWaitFor([&] { return item.property("shown").toBool(); }, 5000));
    scene.settle();  // the item reports what it draws once its bindings have settled

    // A press arrives in the widget's own coordinates and is mapped to the picture's pixels: the widget is drawn at
    // several times the 40 x 20 picture, so a mapping that left a point as it is would hit other regions.
    item.setWidth(200);
    item.setHeight(100);
    REQUIRE(QTest::qWaitFor([&] { return item.property("factor").toDouble() > 1.5; }, 5000));
    double const scale = std::min(item.width() / 40.0, item.height() / 20.0);
    CHECK(item.property("factor").toDouble() == Catch::Approx(scale));
    auto const press = [&image](double x, double y) { base(*image).call("press", x, y); };
    press(1.0 * scale, 1.0 * scale);    // picture (1, 1): region a
    press(7.0 * scale, 7.0 * scale);    // picture (7, 7): both hold it, b lies over a
    press(30.0 * scale, 15.0 * scale);  // picture (30, 15): none
    // At natural size these coordinates would be (1, 1) and (7, 7) too: a press at the widget's own pixel (7, 7) is
    // the picture's (1.4, 1.4), region a, so it tells the two mappings apart.
    press(7.0, 7.0);
    CHECK(events == std::vector<std::string>{"region a", "region b", "click", "region a"});

    auto const regions = itemsNamed(item, QStringLiteral("region"));
    REQUIRE(regions.size() == 2);
    CHECK(regions.front()->property("border").isValid());
    events.clear();
    base(*image).call("activate", 0);
    CHECK(events == std::vector<std::string>{"region a"});
}

TEST_CASE("qt_quick widgets: a picture with many regions is one Tab stop, and the arrows go through them",
          "[qt_quick][image]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto image = scene.backend().createImage(column.get());
    auto button = scene.backend().createButton(column.get());
    button->setLabel("after");
    std::vector<std::string> events;
    image->setOnRegion([&events](std::string const& regionId) { events.push_back(regionId); });
    std::vector<ui::ImageRegion> regions;
    regions.reserve(500);
    for (int at = 0; at < 500; ++at) {
        int const row = at / 25;
        regions.push_back({.id = "r" + std::to_string(at),
                           .x = static_cast<double>(at % 25),
                           .y = static_cast<double>(row),
                           .width = 1,
                           .height = 1});
    }
    image->setRegions(regions);
    image->setSource(
        {.state = ui::ImageSource::State::Ready, .bytes = ui::imageBytes(pngBytes(25, 20)), .mediaType = "image/png"});
    scene.settle();
    QQuickItem& item = Scene::itemOf(*image);
    REQUIRE(QTest::qWaitFor([&] { return item.property("shown").toBool(); }, 5000));
    scene.settle();  // the item reports what it draws once its bindings have settled
    item.forceActiveFocus();
    scene.key(Qt::Key_Right);
    scene.key(Qt::Key_Down);
    scene.key(Qt::Key_Return);
    CHECK(events == std::vector<std::string>{"r26"});
    scene.key(Qt::Key_Tab);
    CHECK_FALSE(item.hasActiveFocus());
    CHECK(morph::qt_quick::detail::baseOf(*button)->focusTarget()->hasActiveFocus());
}

TEST_CASE("qt_quick widgets: a width fit with a zoom is as wide as it is drawn, and a cover fit cuts what overflows",
          "[qt_quick][image]") {
    Scene scene;
    auto image = scene.backend().createImage(nullptr);
    image->setRegions({
        {.id = "in", .x = 0, .y = 0, .width = 10, .height = 10},
        {.id = "out", .x = 500, .y = 0, .width = 10, .height = 10},
    });
    image->setSource(
        {.state = ui::ImageSource::State::Ready, .bytes = ui::imageBytes(pngBytes(40, 20)), .mediaType = "image/png"});
    image->setFit(ui::ImageFit::Width);
    image->setScale(3.0);
    scene.settle();
    QQuickItem& item = Scene::itemOf(*image);
    REQUIRE(QTest::qWaitFor([&] { return item.property("shown").toBool(); }, 5000));
    scene.settle();  // the item reports what it draws once its bindings have settled
    // The item is the drawn size, three times the width it fills, and not the width its container gave it.
    double const available = item.property("availableWidth").toDouble();
    double const fills = available > 0 ? available : 40.0;
    CHECK(item.implicitWidth() == Catch::Approx(fills * 3.0));
    CHECK(item.implicitHeight() == Catch::Approx(fills * 3.0 / 2.0));
    CHECK(item.width() == Catch::Approx(item.implicitWidth()));
    CHECK_FALSE(item.clip());

    image->setFit(ui::ImageFit::Cover);
    item.setWidth(100);
    item.setHeight(100);
    scene.settle();
    CHECK(item.clip());
    // A region the cut leaves outside the item is neither drawn nor reachable by focus.
    auto const regions = itemsNamed(item, QStringLiteral("region"));
    REQUIRE(regions.size() == 2);
    CHECK(regions.front()->isVisible());
    CHECK_FALSE(regions.back()->isVisible());
}

TEST_CASE("qt_quick widgets: a file picker tells the client when the value it showed is gone",
          "[qt_quick][browser-files]") {
    Scene scene;
    std::vector<std::string> released;
    scene.backend().setBrowserFileReleaser([&released](std::string const& shown) { released.push_back(shown); });
    {
        auto picker = scene.backend().createFilePicker(nullptr, ui::FilePickerMode::Open);
        picker->setOnPicked([](std::string const&) {});
        picker->setPath("browser-file:1");
        CHECK(released.empty());
        picker->setPath("browser-file:1");  // the same value again: nothing went
        CHECK(released.empty());
        picker->setPath("browser-file:2");
        CHECK(released == std::vector<std::string>{"browser-file:1"});
        // A pick is only asked for: the value it would replace stays until the application answers.
        base(*picker).call("pick", QStringLiteral("browser-file:3"));
        CHECK(released == std::vector<std::string>{"browser-file:1"});
        picker->setPath("");
        CHECK(released == std::vector<std::string>{"browser-file:1", "browser-file:2", "browser-file:3"});
        picker->setPath("browser-file:4");
        CHECK(released.size() == 3);  // nothing was shown before it, so nothing went
    }
    // The picker goes with its screen, and takes the value it showed with it.
    CHECK(released.size() == 4);
    CHECK(released.back() == "browser-file:4");
}

// Mutation: release the shown value at the pick (the refusal then shows a released token), or keep the value before a
// pick past the next pick (an accepted pick's predecessor is never released).
TEST_CASE("qt_quick widgets: a file picker keeps the value it showed until the application answers a pick",
          "[qt_quick][browser-files]") {
    Scene scene;
    std::vector<std::string> released;
    scene.backend().setBrowserFileReleaser([&released](std::string const& shown) { released.push_back(shown); });
    {
        auto picker = scene.backend().createFilePicker(nullptr, ui::FilePickerMode::Open);
        picker->setOnPicked([](std::string const&) {});
        picker->setPath("browser-file:2");
        // Refused: the application re-asserts the value it holds, and the refused pick is what went.
        base(*picker).call("pick", QStringLiteral("browser-file:3"));
        CHECK(released.empty());
        picker->setPath("browser-file:2");
        CHECK(released == std::vector<std::string>{"browser-file:3"});
        CHECK(dynamic_cast<detail::FilePickerImpl&>(*picker).shownText() == "browser-file:2");
        // Kept: an accepted pick is not sent back, so its predecessor goes at the next pick.
        base(*picker).call("pick", QStringLiteral("browser-file:4"));
        CHECK(released.size() == 1);
        base(*picker).call("pick", QStringLiteral("browser-file:5"));
        CHECK(released == std::vector<std::string>{"browser-file:3", "browser-file:2"});
        // A pick in flight when the screen closes: both the pick and the value it would replace go.
    }
    CHECK(released ==
          std::vector<std::string>{"browser-file:3", "browser-file:2", "browser-file:4", "browser-file:5"});
}

TEST_CASE("qt_quick widgets: a file picker asks the browser's chooser, and reports the token it answers",
          "[qt_quick][browser-files]") {
    Scene scene;
    auto picker = scene.backend().createFilePicker(nullptr, ui::FilePickerMode::Open);
    std::vector<std::string> picked;
    picker->setOnPicked([&picked](std::string const& path) { picked.push_back(path); });
    int asked = 0;
    std::function<void(std::vector<std::string>)> finish;
    scene.backend().setBrowserFilePicker([&asked, &finish](std::function<void(std::vector<std::string>)> done) {
        ++asked;
        finish = std::move(done);
    });
    scene.settle();
    QQuickItem& item = Scene::itemOf(*picker);
    // Native builds do not run on a page, so the page's input is turned on here.
    item.setProperty("browserPicker", true);
    base(*picker).call("browse");
    CHECK(asked == 1);
    CHECK(picked.empty());
    REQUIRE(finish);
    finish({"browser-file:7", "browser-file:8"});
    CHECK(picked == std::vector<std::string>{"browser-file:7"});
    CHECK(base(*picker).shownText() == "browser-file:7");

    // A read-only picker opens nothing.
    picker->setReadOnly(true);
    base(*picker).call("browse");
    CHECK(asked == 1);

    // An answer that arrives after the picker is gone reports nothing.
    picker->setReadOnly(false);
    base(*picker).call("browse");
    CHECK(asked == 2);
    picker.reset();
    finish({"browser-file:9"});
    CHECK(picked.size() == 1);
}

TEST_CASE("qt_quick widgets: the field state shows errors, required, stale", "[qt_quick]") {
    Scene scene;
    auto text = scene.backend().createText(nullptr);
    text->setErrors({"Too long", "Not a number"});
    text->setRequired(true);
    text->setStale(true);
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*text);
    CHECK(item.property("errors").toStringList() ==
          QStringList{QStringLiteral("Too long"), QStringLiteral("Not a number")});
    CHECK(item.property("required").toBool());
    CHECK(item.opacity() < 1.0);
    text->setStale(false);
    CHECK(item.opacity() == 1.0);
}

// Mutation: leave `removable` unwritten in BadgeImpl::setOnRemove (no remove button is shown or reached).
TEST_CASE("qt_quick widgets: a removable badge's remove button is named and removes it", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto plain = scene.backend().createBadge(column.get());
    plain->setText("Plain");
    auto badge = scene.backend().createBadge(column.get());
    badge->setText("Result");
    int removals = 0;
    badge->setOnRemove([&removals] { ++removals; }, "Remove Result");
    scene.settle();
    auto* const remove = Scene::itemOf(*badge).findChild<QQuickItem*>(QStringLiteral("remove"));
    REQUIRE(remove != nullptr);
    CHECK(remove->isVisible());
    // A badge that is not removable has no remove button: it is not made, or is hidden.
    auto const* const plainRemove = Scene::itemOf(*plain).findChild<QQuickItem*>(QStringLiteral("remove"));
    CHECK((plainRemove == nullptr || !plainRemove->isVisible()));

    bool const wasActive = QAccessible::isActive();
    QAccessible::setActive(true);
    QAccessibleInterface const* const named = QAccessible::queryAccessibleInterface(remove);
    REQUIRE(named != nullptr);
    CHECK(named->text(QAccessible::Name) == QStringLiteral("Remove Result"));
    QAccessible::setActive(wasActive);

    scene.click(*remove);
    CHECK(removals == 1);
    remove->forceActiveFocus();
    scene.key(Qt::Key_Delete);
    CHECK(removals == 2);
}

// Mutation: put `radius: height / 2` back on the badge's fill (the radius check fails), or draw the label in
// `Theme.bodyFont` (the size and weight checks fail).
TEST_CASE("qt_quick widgets: a filled badge is a tag in the small strong step", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const badge = scene.backend().createBadge(column.get());
    badge->setTone(ui::Tone::Ok);
    badge->setText("Released");
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    QQuickItem& item = Scene::itemOf(*badge);
    QQuickItem const* const fill = findNamed(item, QStringLiteral("fill"));
    QQuickItem const* const label = findNamed(item, QStringLiteral("label"));
    REQUIRE(fill != nullptr);
    REQUIRE(label != nullptr);
    CHECK(fill->property("radius").toReal() == theme->property("radiusBadge").toReal());
    auto const font = label->property("font").value<QFont>();
    CHECK(font.pixelSize() == static_cast<int>(theme->property("smallPixels").toReal()));
    CHECK(static_cast<int>(font.weight()) == theme->property("strongWeight").toInt());
    CHECK(item.height() <= label->implicitHeight() + 2);
}

// Mutations: leave `wrap` unwritten (the area keeps `TextEdit::Wrap`); write it to the single-line field's QML.
TEST_CASE("qt_quick widgets: a multiline input wraps its lines unless told not to", "[qt_quick]") {
    // QML's `TextEdit.NoWrap` and `TextEdit.Wrap`, as `wrapMode` reads them.
    constexpr int kTextEditNoWrap = 0;
    constexpr int kTextEditWrap = 4;
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const wrapped = scene.backend().createTextInput(column.get(), ui::TextInputMode::Multiline);
    auto const code = scene.backend().createTextInput(column.get(), ui::TextInputMode::Multiline);
    code->setWrap(false);
    scene.settle();
    auto const areaOf = [](ui::Widget const& widget) -> QQuickItem& {
        QList<QQuickItem*> const areas = Scene::itemsOf(Scene::itemOf(widget), "QQuickTextArea");
        REQUIRE_FALSE(areas.isEmpty());
        return *areas.front();
    };
    CHECK(areaOf(*wrapped).property("wrapMode").toInt() == kTextEditWrap);
    CHECK(areaOf(*code).property("wrapMode").toInt() == kTextEditNoWrap);
}

// Mutations: leave `textAlign` unwritten (the text starts at the leading edge); draw the prominent field at
// `Font.DemiBold` (its weight reads 600); ignore `mono` (the family is the body's); lay the text out from the
// field's own padding alone (it starts under the prefix).
TEST_CASE("qt_quick widgets: an input's alignment, mono face, prefix and prominent weight", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const value = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    value->setText("0.21");
    value->setAlign(ui::Align::End);
    value->setUnit("%");
    auto const mono = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    mono->setText("S-26-104170");
    mono->setMono(true);
    auto const focal = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    focal->setEmphasis(ui::InputEmphasis::Prominent);
    focal->setMono(true);
    focal->setPlaceholder("Scan a barcode");
    auto const window = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    window->setText("7");
    window->setPrefix("±");
    auto const plain = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    plain->setText("x");
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    auto const fieldOf = [](ui::Widget const& widget) -> QQuickItem& {
        QList<QQuickItem*> const fields = Scene::itemsOf(Scene::itemOf(widget), "QQuickTextField");
        REQUIRE_FALSE(fields.isEmpty());
        return *fields.front();
    };

    QQuickItem const& valueField = fieldOf(*value);
    CHECK(valueField.property("horizontalAlignment").toInt() == static_cast<int>(Qt::AlignRight));
    CHECK(Scene::itemOf(*value).property("tabularFigures").toBool());
    CHECK(fieldOf(*plain).property("horizontalAlignment").toInt() == static_cast<int>(Qt::AlignLeft));

    QStringList const monoFamilies = theme->property("monoFamilies").toStringList();
    auto const monoFont = fieldOf(*mono).property("font").value<QFont>();
    CHECK((monoFamilies.isEmpty() || monoFamilies.contains(monoFont.family())));
    CHECK(monoFont.family() != fieldOf(*plain).property("font").value<QFont>().family());

    auto const focalFont = fieldOf(*focal).property("font").value<QFont>();
    CHECK(static_cast<int>(focalFont.weight()) == theme->property("strongWeight").toInt());
    CHECK(focalFont.pixelSize() == static_cast<int>(std::lround(theme->property("headingPixels").toReal())));
    CHECK_FALSE(focalFont.italic());

    QQuickItem const& windowField = fieldOf(*window);
    QQuickItem const* const prefix = windowField.findChild<QQuickItem*>(QStringLiteral("prefix"));
    REQUIRE(prefix != nullptr);
    CHECK(prefix->isVisible());
    CHECK(prefix->x() == fieldOf(*plain).property("leftPadding").toReal());
    CHECK(windowField.property("leftPadding").toReal() >= prefix->x() + prefix->width());
    CHECK(Scene::itemOf(*window).property("accessibleDescription").toString() == QStringLiteral("±"));
    CHECK_FALSE(windowField.findChild<QQuickItem*>(QStringLiteral("unit"))->isVisible());
}

// Mutation: draw a removable badge as a tag (the border is the tone's, the height the tag's).
TEST_CASE("qt_quick widgets: a removable badge is a chip", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const badge = scene.backend().createBadge(column.get());
    badge->setText("Status: Released");
    badge->setOnRemove([] {}, "Remove");
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    QQuickItem& item = Scene::itemOf(*badge);
    QQuickItem const* const fill = findNamed(item, QStringLiteral("fill"));
    REQUIRE(fill != nullptr);
    QObject const* const border = fill->property("border").value<QObject*>();
    REQUIRE(border != nullptr);
    CHECK(border->property("color").value<QColor>() == theme->property("controlBorder").value<QColor>());
    CHECK(border->property("width").toReal() == 1.0);
    CHECK(fill->property("color").value<QColor>() == theme->property("controlSurface").value<QColor>());
    CHECK(item.height() == theme->property("targetHeight").toReal() - 6);
}

TEST_CASE("qt_quick widgets: the display kinds show what they are given", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto busy = scene.backend().createBusy(column.get());
    busy->setActive(true);
    busy->setLabel("Loading");
    auto badge = scene.backend().createBadge(column.get());
    badge->setTone(ui::Tone::Warn);
    badge->setText("Late");
    badge->setIcon("!");
    auto progress = scene.backend().createProgress(column.get());
    progress->setValue(0.25);
    progress->setLabel("A quarter");
    auto steps = scene.backend().createSteps(column.get());
    steps->setSteps(
        {{.label = "One", .state = ui::StepState::Done}, {.label = "Two", .state = ui::StepState::Active}});
    steps->setCurrent(1);
    auto pairs = scene.backend().createKeyValue(column.get());
    pairs->setItems({{.label = "Mass", .value = "10 g"}});
    auto empty = scene.backend().createEmptyState(column.get());
    empty->setTitle("Nothing yet");
    empty->setText("Add one");
    empty->setIcon("+");
    empty->setActionLabel("Add");
    int actions = 0;
    empty->setOnAction([&actions] { ++actions; });
    auto spacer = scene.backend().createSpacer(column.get());
    scene.settle();
    CHECK(Scene::itemOf(*busy).property("active").toBool());
    CHECK(base(*badge).shownText() == "Late");
    CHECK(Scene::itemOf(*badge).property("tone").toInt() == 3);
    CHECK(Scene::itemOf(*progress).property("value").toDouble() == 0.25);
    progress->setValue(std::nullopt);
    CHECK(Scene::itemOf(*progress).property("value").toDouble() < 0);
    CHECK(Scene::itemOf(*steps).property("current").toInt() == 1);
    steps->setCurrent(std::nullopt);
    CHECK(Scene::itemOf(*steps).property("current").toInt() == -1);
    CHECK(Scene::itemOf(*pairs).property("items").toList().size() == 1);
    CHECK(base(*empty).shownText() == "Nothing yet");
    auto const* const action = Scene::itemOf(*empty).findChild<QQuickItem*>(QStringLiteral("action"));
    REQUIRE(action != nullptr);
    scene.click(*action);
    CHECK(actions == 1);
}

// A value with no natural break point (a UUID-shaped token) must wrap within whatever width the key-value pair is
// given, not overflow it: the value label's own height grows to fit the wrapped lines instead of its width growing
// past the container.
TEST_CASE("qt_quick widgets: key-value wraps a long value instead of overflowing a fixed width", "[qt_quick]") {
    Scene scene;
    auto wide = scene.backend().createKeyValue(nullptr);
    wide->setItems({{.label = "Id", .value = "f47ac10b-58cc-4372-a567-0e02b2c3d4790e02b2c3d4790e02b2c3d479"}});
    scene.settle();
    double const unconstrainedHeight = Scene::itemOf(*wide).implicitHeight();

    auto narrow = scene.backend().createKeyValue(nullptr);
    narrow->setLayout({.width = ui::Sizing::fixed(20), .height = {}});
    narrow->setItems({{.label = "Id", .value = "f47ac10b-58cc-4372-a567-0e02b2c3d4790e02b2c3d4790e02b2c3d479"}});
    scene.settle();
    // A label that only grows past its given width would keep overflowing; wrapping instead grows its height.
    CHECK(Scene::itemOf(*narrow).implicitHeight() > unconstrainedHeight);
}

namespace {

// The warnings Qt logs that name a polish loop, counted while a `PolishCounter` lives.
int& polishWarnings() {
    static int count = 0;
    return count;
}

void countPolish(QtMsgType type, QMessageLogContext const& context, QString const& message) {
    static_cast<void>(context);
    if (type == QtWarningMsg && message.contains(QStringLiteral("polish"))) {
        ++polishWarnings();
    }
}

class PolishCounter {
public:
    PolishCounter() : _previous{qInstallMessageHandler(countPolish)} { polishWarnings() = 0; }
    ~PolishCounter() { qInstallMessageHandler(_previous); }
    PolishCounter(PolishCounter const&) = delete;
    PolishCounter& operator=(PolishCounter const&) = delete;
    PolishCounter(PolishCounter&&) = delete;
    PolishCounter& operator=(PolishCounter&&) = delete;

private:
    QtMessageHandler _previous;
};

}  // namespace

// Mutation: cap the value column at the grid's width less a caption width the captions write back while the grid
// polishes (the Containers = needed pair loops).
TEST_CASE("qt_quick widgets: a key-value lays out without a polish loop, whatever its text widths", "[qt_quick]") {
    std::vector<std::pair<std::string, std::string>> const pairs{{"Containers", "needed"},
                                                                 {"Containers", "180 needed"},
                                                                 {"Containers", "x"},
                                                                 {"Container", "180 needed"},
                                                                 {"Containers", "xxxxxxxxxx"}};
    for (auto const& [caption, value] : pairs) {
        CAPTURE(caption, value);
        PolishCounter const counter;
        Scene scene;
        auto pair = scene.backend().createKeyValue(nullptr);
        pair->setItems({{.label = caption, .value = value}});
        scene.settle();
        CHECK(polishWarnings() == 0);
    }
}

// Mutation: leave the label visible while inactive (the label stays visible and the size is the label's).
TEST_CASE("qt_quick widgets: an inactive busy shows neither its indicator nor its label, and takes no room",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto busy = scene.backend().createBusy(column.get());
    busy->setLabel("Loading\u2026");
    busy->setActive(false);
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*busy);
    auto const* const label = item.findChild<QQuickItem*>(QStringLiteral("label"));
    REQUIRE(label != nullptr);
    CHECK_FALSE(label->isVisible());
    CHECK(item.implicitWidth() == 0.0);
    CHECK(item.implicitHeight() == 0.0);
    busy->setActive(true);
    scene.settle();
    CHECK(label->isVisible());
    CHECK(item.implicitWidth() > 0.0);
    CHECK(item.implicitHeight() > 0.0);
}

TEST_CASE("qt_quick widgets: a banner's action and dismissal reach their handlers", "[qt_quick]") {
    Scene scene;
    auto banner = scene.backend().createBanner(nullptr);
    banner->setTone(ui::Tone::Err);
    banner->setText("Failed");
    banner->setActionLabel("Retry");
    banner->setDismissible(true);
    std::vector<std::string> log;
    banner->setOnAction([&log] { log.emplace_back("action"); });
    banner->setOnDismiss([&log] { log.emplace_back("dismiss"); });
    scene.settle();
    CHECK(base(*banner).shownText() == "Failed");
    QQuickItem const& item = Scene::itemOf(*banner);
    scene.click(*item.findChild<QQuickItem*>(QStringLiteral("action")));
    scene.click(*item.findChild<QQuickItem*>(QStringLiteral("dismiss")));
    CHECK(log == std::vector<std::string>{"action", "dismiss"});
    CHECK(item.isVisible());
}

// Mutation: put the frame's radius back to 0; leave the message without a colour (it draws in the palette's black);
// draw the action as the Basic style's button (its background has no ghost flag).
TEST_CASE(
    "qt_quick widgets: a banner is a rounded frame, its message is in the tone's colour, its action is a ghost "
    "button",
    "[qt_quick]") {
    Scene scene;
    auto banner = scene.backend().createBanner(nullptr);
    banner->setTone(ui::Tone::Err);
    banner->setSpans({{.text = "Refused: ", .strong = true}, {.text = "the field is empty"}});
    banner->setActionLabel("Go to the field");
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    QQuickItem const& item = Scene::itemOf(*banner);
    auto const* const frame = item.findChild<QQuickItem*>(QStringLiteral("frame"));
    REQUIRE(frame != nullptr);
    CHECK(frame->property("radius").toReal() == theme->property("radiusControl").toReal());
    CHECK(frame->property("radius").toReal() > 0);
    auto const* const message = item.findChild<QQuickItem*>(QStringLiteral("message"));
    REQUIRE(message != nullptr);
    CHECK(message->property("color").value<QColor>() == theme->property("error").value<QColor>());
    auto const* const action = item.findChild<QQuickItem*>(QStringLiteral("action"));
    REQUIRE(action != nullptr);
    auto const* const background = action->property("background").value<QObject*>();
    REQUIRE(background != nullptr);
    CHECK(background->property("ghost").toBool());
}

TEST_CASE("qt_quick widgets: a menu reports the path of a choosable entry and nothing else", "[qt_quick]") {
    Scene scene;
    auto menu = scene.backend().createMenu(nullptr, ui::MenuStyle::Bar);
    std::vector<std::vector<std::size_t>> paths;
    menu->setOnActivate([&paths](std::vector<std::size_t> path) { paths.push_back(std::move(path)); });
    menu->setItems(
        {{.label = "File", .items = {{.label = "Open", .keys = "Ctrl+O"}, {.label = "Gone", .enabled = false}}},
         {.label = "Wrap", .checked = true}});
    scene.settle();
    auto& impl = dynamic_cast<detail::MenuImpl&>(*menu);
    impl.choose({0, 0});
    impl.choose({0, 1});
    impl.choose({0});
    impl.choose({7});
    impl.choose({1});
    CHECK(paths == std::vector<std::vector<std::size_t>>{{0, 0}, {1}});
    // A click on a top-level entry without a submenu chooses it.
    QQuickItem& item = Scene::itemOf(*menu);
    QList<QQuickItem*> const buttons = Scene::itemsOf(item, "QQuickToolButton");
    REQUIRE(buttons.size() == 2);
    scene.click(*buttons.at(1));
    CHECK(paths.size() == 3);
    CHECK(detail::choosable(std::vector<ui::MenuEntry>{{.label = "x"}}, {0}));
    CHECK_FALSE(detail::choosable(std::vector<ui::MenuEntry>{{.label = "x"}}, {}));
}

TEST_CASE("qt_quick widgets: the common properties reach the item", "[qt_quick]") {
    Scene scene;
    auto text = scene.backend().createText(nullptr);
    text->setAccessibleName("Greeting");
    text->setAccessibleRole("heading");
    text->setAccessibleRole("not-a-role");
    text->setTestId("greeting");
    text->setTooltip("Says hello");
    text->setSurface("card");
    text->setLayout({.width = ui::Sizing::fixed(10), .height = ui::Sizing::stretch(2)});
    text->setVisible(false);
    text->setEnabled(false);
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*text);
    CHECK(item.property("a11yName").toString() == QStringLiteral("Greeting"));
    CHECK(item.property("a11yRole").toInt() == 0);
    CHECK(item.objectName() == QStringLiteral("greeting"));
    CHECK(item.property("tooltip").toString() == QStringLiteral("Says hello"));
    CHECK(item.property("surface").toString() == QStringLiteral("card"));
    CHECK(item.property("widthKind").toInt() == 1);
    CHECK(item.property("widthAmount").toInt() == 10);
    CHECK(item.property("heightKind").toInt() == 2);
    CHECK_FALSE(item.isVisible());
    CHECK_FALSE(item.isEnabled());
    CHECK_FALSE(base(*text).ownVisible());
    CHECK_FALSE(base(*text).ownEnabled());
}

TEST_CASE("qt_quick widgets: a widget the user cannot reach takes no toggle, choice or move", "[qt_quick]") {
    Scene scene;
    auto panel = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto inner = scene.backend().createStack(panel.get(), ui::Axis::Vertical);
    auto box = scene.backend().createCheckbox(inner.get());
    auto slider = scene.backend().createSlider(inner.get());
    int changes = 0;
    box->setOnToggle([&changes](bool) { ++changes; });
    slider->setOnChange([&changes](std::int64_t) { ++changes; });
    slider->setRange(0, 10, 1);
    scene.settle();
    panel->setEnabled(false);
    scene.click(Scene::controlOf(*box));
    slider->focus();
    scene.key(Qt::Key_Right);
    CHECK(changes == 0);
    panel->setEnabled(true);
    panel->setVisible(false);
    slider->focus();
    scene.key(Qt::Key_Right);
    CHECK(changes == 0);
    panel->setVisible(true);
    scene.click(Scene::controlOf(*box));
    CHECK(changes == 1);
}

TEST_CASE("qt_quick widgets: keys cross as text, an int64 above 2^53 unchanged", "[qt_quick]") {
    std::int64_t const big = (std::int64_t{1} << 53) + 1;
    CHECK(detail::encodeKey(ui::Key{big}) == QStringLiteral("i:9007199254740993"));
    CHECK(detail::decodeKey(QStringLiteral("i:9007199254740993")) == ui::Key{big});
    CHECK(detail::decodeKey(QStringLiteral("s:7")) == ui::Key{std::string{"7"}});
    CHECK(detail::decodeKey(QStringLiteral("i:7")) == ui::Key{std::int64_t{7}});
    CHECK_FALSE(detail::decodeKey(QStringLiteral("i:7x")).has_value());
    CHECK_FALSE(detail::decodeKey(QStringLiteral("i:")).has_value());
    CHECK_FALSE(detail::decodeKey(QStringLiteral("7")).has_value());
}

TEST_CASE("qt_quick widgets: chords match exactly the modifiers pressed", "[qt_quick]") {
    CHECK(detail::chordMatches("Ctrl+S", Qt::Key_S, Qt::ControlModifier));
    CHECK(detail::chordMatches("ctrl+s", Qt::Key_S, Qt::ControlModifier) == false);
    CHECK(detail::chordMatches("Ctrl+s", Qt::Key_S, Qt::ControlModifier));
    CHECK_FALSE(detail::chordMatches("Ctrl+S", Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier));
    CHECK(detail::chordMatches("Enter", Qt::Key_Enter, Qt::KeypadModifier));
    CHECK(detail::chordMatches("Enter", Qt::Key_Return, {}));
    CHECK(detail::chordMatches("Shift+F12", Qt::Key_F12, Qt::ShiftModifier));
    CHECK(detail::chordMatches("Alt+Meta+Delete", Qt::Key_Delete, Qt::AltModifier | Qt::MetaModifier));
    CHECK(detail::chordMatches("Esc", Qt::Key_Escape, {}));
    CHECK(detail::chordMatches("Ctrl+1", Qt::Key_1, Qt::ControlModifier));
    CHECK_FALSE(detail::chordKey("Ctrl+Ctrl+S").has_value());
    CHECK_FALSE(detail::chordKey("Hyper+S").has_value());
    CHECK_FALSE(detail::chordKey("F25").has_value());
    CHECK_FALSE(detail::chordKey("F0").has_value());
    CHECK_FALSE(detail::chordKey("Ctrl+").has_value());
    CHECK_FALSE(detail::chordKey("Ctrl+\x7f").has_value());
    CHECK_FALSE(detail::chordKey("Ctrl+ ").has_value());
    CHECK_FALSE(detail::chordMatches("Hyper+S", Qt::Key_S, {}));
}

// Mutation: refuse a one-character key name other than a letter or a digit (the grid's insert and delete chords match
// nothing), or take `=` alone for Ctrl+Shift+= (a US layout reports `+`).
TEST_CASE("qt_quick widgets: a chord may name a punctuation key, and Shift+= also matches the + it reports",
          "[qt_quick]") {
    CHECK(detail::chordMatches("Ctrl+-", Qt::Key_Minus, Qt::ControlModifier));
    CHECK_FALSE(detail::chordMatches("Ctrl+-", Qt::Key_Minus, Qt::ControlModifier | Qt::ShiftModifier));
    CHECK(detail::chordMatches("Ctrl+Shift+=", Qt::Key_Equal, Qt::ControlModifier | Qt::ShiftModifier));
    CHECK(detail::chordMatches("Ctrl+Shift+=", Qt::Key_Plus, Qt::ControlModifier | Qt::ShiftModifier));
    CHECK_FALSE(detail::chordMatches("Ctrl+Shift+=", Qt::Key_Plus, Qt::ControlModifier));
    CHECK_FALSE(detail::chordMatches("Ctrl+=", Qt::Key_Plus, Qt::ControlModifier));
    CHECK(detail::chordMatches("Ctrl+?", Qt::Key_Question, Qt::ControlModifier));
    CHECK(detail::chordKey("Ctrl+-") == QKeyCombination{Qt::ControlModifier, Qt::Key_Minus});
}

// Mutation: compare a Backtab press against Tab as it comes (no Shift+Tab chord fires), or let a plain Tab chord take
// Backtab.
TEST_CASE("qt_quick widgets: Shift+Tab chords match the Backtab key Qt delivers for them", "[qt_quick]") {
    CHECK(detail::chordMatches("Shift+Tab", Qt::Key_Backtab, Qt::ShiftModifier));
    CHECK(detail::chordMatches("Ctrl+Shift+Tab", Qt::Key_Backtab, Qt::ControlModifier | Qt::ShiftModifier));
    CHECK(detail::chordMatches("Shift+Tab", Qt::Key_Tab, Qt::ShiftModifier));
    CHECK_FALSE(detail::chordMatches("Tab", Qt::Key_Backtab, Qt::ShiftModifier));
    CHECK_FALSE(detail::chordMatches("Ctrl+Shift+Tab", Qt::Key_Backtab, Qt::ShiftModifier));
    // What pressing the chord sends is what the platform sends, so a harness pressing it exercises the same path.
    CHECK(detail::chordKey("Shift+Tab") == QKeyCombination{Qt::ShiftModifier, Qt::Key_Backtab});
    CHECK(detail::chordKey("Tab") == QKeyCombination{Qt::Key_Tab});
}

// Mutation: drop Home from the key table, or compare names without regard to case (Qt Quick then refuses a chord the
// terminal recognises, or recognises one it refuses).
TEST_CASE("qt_quick widgets: Qt Quick recognises exactly the chords of the shared cases", "[qt_quick]") {
    for (ui::testing::ChordCase const& chordCase : ui::testing::kChordCases) {
        INFO(std::string{chordCase.chord});
        std::optional<QKeyCombination> const pressed = detail::chordKey(chordCase.chord);
        CHECK(pressed.has_value() == chordCase.recognised);
        if (pressed) {
            CHECK(detail::chordMatches(chordCase.chord, pressed->key(), pressed->keyboardModifiers()));
        }
    }
}

// Mutation: map PageUp to PageDown, or Meta to Alt (the chord then fires on another key).
TEST_CASE("qt_quick widgets: each named key and modifier maps to Qt's own", "[qt_quick]") {
    struct Named {
        std::string_view chord;
        Qt::Key key;
    };
    for (Named const named :
         {Named{.chord = "Enter", .key = Qt::Key_Return}, Named{.chord = "Esc", .key = Qt::Key_Escape},
          Named{.chord = "Escape", .key = Qt::Key_Escape}, Named{.chord = "Tab", .key = Qt::Key_Tab},
          Named{.chord = "Backspace", .key = Qt::Key_Backspace}, Named{.chord = "Delete", .key = Qt::Key_Delete},
          Named{.chord = "Insert", .key = Qt::Key_Insert}, Named{.chord = "Home", .key = Qt::Key_Home},
          Named{.chord = "End", .key = Qt::Key_End}, Named{.chord = "PageUp", .key = Qt::Key_PageUp},
          Named{.chord = "PageDown", .key = Qt::Key_PageDown}, Named{.chord = "Up", .key = Qt::Key_Up},
          Named{.chord = "Down", .key = Qt::Key_Down}, Named{.chord = "Left", .key = Qt::Key_Left},
          Named{.chord = "Right", .key = Qt::Key_Right}, Named{.chord = "Space", .key = Qt::Key_Space},
          Named{.chord = "F1", .key = Qt::Key_F1}, Named{.chord = "F24", .key = Qt::Key_F24}}) {
        INFO(std::string{named.chord});
        CHECK(detail::chordMatches(named.chord, named.key, {}));
        CHECK(detail::chordKey(named.chord) == QKeyCombination{named.key});
    }
    CHECK(detail::chordMatches("Meta+K", Qt::Key_K, Qt::MetaModifier));
    CHECK_FALSE(detail::chordMatches("Meta+K", Qt::Key_K, Qt::AltModifier));
    CHECK(detail::chordMatches("Ctrl+Alt+Shift+Meta+F5", Qt::Key_F5,
                               Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier));
    CHECK(detail::chordKey("Ctrl++") == QKeyCombination{Qt::ControlModifier, Qt::Key_Plus});
}

// Mutations: report the pointer at the press (the layout moves under the finger); take a hover for a press.
TEST_CASE("qt_quick widgets: the pointer is the last press's, told once it is let go", "[qt_quick]") {
    Scene scene;
    auto button = scene.backend().createButton(nullptr);
    scene.settle();
    std::unique_ptr<QPointingDevice> const screen{QTest::createTouchDevice()};
    std::vector<std::string> heard;
    scene.backend().setOnSurface([&] { heard.push_back(scene.backend().pointer()); });
    QPoint const at{5, 5};
    scene.click(Scene::itemOf(*button));
    scene.settle();
    CHECK(scene.backend().pointer() == "fine");
    heard.clear();
    QTest::touchEvent(&scene.window(), screen.get()).press(0, at);
    scene.settle();
    CHECK(heard.empty());
    QTest::touchEvent(&scene.window(), screen.get()).release(0, at);
    scene.settle();
    CHECK(heard == std::vector<std::string>{"coarse"});
    QTest::mouseMove(&scene.window(), at);
    scene.settle();
    CHECK(scene.backend().pointer() == "coarse");
    QTest::mouseClick(&scene.window(), Qt::LeftButton, {}, at);
    scene.settle();
    CHECK(heard == std::vector<std::string>{"coarse", "fine"});
}

// Mutation: class the host by its height in pixels, or by another unit than its width.
TEST_CASE("qt_quick widgets: the backend's height class follows the host's height in units", "[qt_quick]") {
    Scene scene;
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    double const unit = theme->property("unitWidth").toDouble();
    REQUIRE(unit > 0);
    scene.window().resize(800, static_cast<int>(std::ceil(100 * unit)));
    scene.settle();
    CHECK(scene.backend().heightClass() == "medium");
    std::vector<std::string> heard;
    scene.backend().setOnSurface([&] { heard.push_back(scene.backend().heightClass()); });
    scene.window().resize(800, static_cast<int>(std::ceil(110 * unit)));
    scene.settle();
    CHECK(heard.empty());
    scene.window().resize(800, static_cast<int>(std::floor(60 * unit)));
    scene.settle();
    CHECK(heard == std::vector<std::string>{"compact"});
}

// Mutation: class the host by its width in pixels (800 px is then `medium`, and the resizes below report other
// classes), or call the listener at registration (it hears the current class first).
TEST_CASE("qt_quick widgets: the backend's width class follows the host's width in units", "[qt_quick]") {
    Scene scene;
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    double const unit = theme->property("unitWidth").toDouble();
    REQUIRE(unit > 0);
    CHECK(scene.backend().widthClass() == ui::widthClassOf(800 / unit));
    scene.window().resize(static_cast<int>(std::ceil(100 * unit)), 600);
    scene.settle();

    std::vector<std::string> classes;
    scene.backend().setOnWidthClass([&classes](std::string const& name) { classes.push_back(name); });
    CHECK(classes.empty());
    for (double const units : {170.0, 120.0, 100.0, 70.0, 75.0}) {
        scene.window().resize(static_cast<int>(std::ceil(units * unit)), 600);
        scene.settle();
    }
    CHECK(classes == std::vector<std::string>{"expanded", "medium", "compact"});
    scene.backend().setOnWidthClass({});
}

TEST_CASE(
    "qt_quick widgets: a primary button is accent-filled, a danger one error-filled, a ghost one transparent "
    "and narrower",
    "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto plain = scene.backend().createButton(column.get());
    auto primary = scene.backend().createButton(column.get());
    auto danger = scene.backend().createButton(column.get());
    auto ghost = scene.backend().createButton(column.get());
    plain->setLabel("Plain");
    primary->setLabel("Go");
    primary->setEmphasis(ui::ButtonEmphasis::Primary);
    danger->setLabel("Drop");
    danger->setEmphasis(ui::ButtonEmphasis::Danger);
    ghost->setLabel("X");
    ghost->setEmphasis(ui::ButtonEmphasis::Ghost);
    scene.settle();
    auto const backgroundItem = [](ui::ButtonWidget& button) {
        QQuickItem const* const control = Scene::itemsOf(Scene::itemOf(button), "QQuickButton").value(0);
        REQUIRE(control != nullptr);
        auto* const fill = control->property("background").value<QQuickItem*>();
        REQUIRE(fill != nullptr);
        return fill;
    };
    auto const background = [&backgroundItem](ui::ButtonWidget& button) {
        return backgroundItem(button)->property("color").value<QColor>();
    };
    CHECK(background(*plain) == QColor{"#ffffff"});
    CHECK(background(*primary) == QColor{"#1565c0"});
    CHECK(background(*danger) == QColor{"#c62828"});
    CHECK(background(*ghost) == QColor{"transparent"});
    // Confirms the implicitWidth floor is lifted for Ghost, not merely that its padding shrank: a plain button keeps
    // its 8-unit background floor regardless of its one-character label, so a ghost button of the same label must
    // measure visibly narrower, not just differently padded within the same floor.
    CHECK(Scene::itemOf(*ghost).implicitWidth() < Scene::itemOf(*plain).implicitWidth());
}

// Whether an Item-style button already composes with a trailing Badge inside a row, or whether the button's own
// fill consumes the row's width first and squeezes or displaces the badge, checked empirically.
TEST_CASE("qt_quick widgets: an Item-style button composes with a trailing Badge in a stretched row", "[qt_quick]") {
    Scene scene;
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    row->setLayout({.width = ui::Sizing::fixed(50), .height = ui::Sizing::content()});
    auto item = scene.backend().createButton(row.get());
    item->setStyle(ui::ButtonStyle::Item);
    item->setLabel("A fairly long sidebar entry label");
    item->setLayout({.width = ui::Sizing::stretch(), .height = ui::Sizing::content()});
    auto badge = scene.backend().createBadge(row.get());
    badge->setText("12");
    scene.settle();
    QQuickItem const& rowItem = Scene::itemOf(*row);
    QQuickItem const& itemItem = Scene::itemOf(*item);
    QQuickItem const& badgeItem = Scene::itemOf(*badge);
    INFO("row " << rowItem.width() << " wide; item at x=" << itemItem.x() << " w=" << itemItem.width()
                << "; badge at x=" << badgeItem.x() << " w=" << badgeItem.width());
    // The badge keeps its own width and is fully inside the row, after the item.
    CHECK(badgeItem.width() > 0.0);
    CHECK(badgeItem.x() >= itemItem.x() + itemItem.width() - 1.0);
    CHECK(badgeItem.x() + badgeItem.width() <= rowItem.width() + 1.0);
    // The item does not consume the row's full width itself: there is room left for the badge beside it.
    CHECK(itemItem.width() < rowItem.width());
}

// The narrower case: an Item-style button given no stretch sizing (content-sized) still composes with a trailing
// Badge — less realistic for a nav rail, but recorded since it behaves differently from the stretched case.
TEST_CASE("qt_quick widgets: a content-sized Item-style button also composes with a trailing Badge", "[qt_quick]") {
    Scene scene;
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto item = scene.backend().createButton(row.get());
    item->setStyle(ui::ButtonStyle::Item);
    item->setLabel("Short");
    auto badge = scene.backend().createBadge(row.get());
    badge->setText("3");
    scene.settle();
    QQuickItem const& itemItem = Scene::itemOf(*item);
    QQuickItem const& badgeItem = Scene::itemOf(*badge);
    INFO("item at x=" << itemItem.x() << " w=" << itemItem.width() << "; badge at x=" << badgeItem.x()
                      << " w=" << badgeItem.width());
    CHECK(badgeItem.width() > 0.0);
    CHECK(badgeItem.x() >= itemItem.x() + itemItem.width() - 1.0);
}

namespace {

/// The width a `PlainText` Text of @p text in @p font lays out to: the characters, never markup.
qreal plainWidth(QQmlEngine& engine, QString const& text, QFont const& font) {
    QQmlComponent component{&engine};
    component.setData("import QtQuick\nText { textFormat: Text.PlainText }", QUrl{});
    std::unique_ptr<QObject> const made{component.create()};
    REQUIRE(made != nullptr);
    made->setProperty("text", text);
    made->setProperty("font", font);
    return made->property("implicitWidth").toReal();
}

/// Every shown Text under @p root whose text holds a bold tag.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
void markupTexts(QQuickItem const& root, QList<QQuickItem const*>& found) {
    for (QQuickItem const* const child : root.childItems()) {
        if (!child->isVisible()) {
            continue;
        }
        if (child->inherits("QQuickText") && child->property("text").toString().contains(QStringLiteral("<b>"))) {
            found.append(child);
        }
        markupTexts(*child, found);
    }
}

}  // namespace

// Mutation: drop one Label's `textFormat`, or the tooltip's content item, and the walk names it.
TEST_CASE("qt_quick widgets: every text a document gives is drawn as its characters, never as markup", "[qt_quick]") {
    Scene scene;
    QString const tagged = QStringLiteral("<b>x</b> & <i>y</i>");
    std::string const raw = tagged.toStdString();
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    int strings = 0;
    // First, so it is inside the window for the pointer to rest on.
    auto tipped = scene.backend().createText(column.get());
    tipped->setText("hover");
    tipped->setTooltip(raw);
    ++strings;
    auto text = scene.backend().createText(column.get());
    text->setText(raw);
    ++strings;
    auto button = scene.backend().createButton(column.get());
    button->setLabel(raw);
    ++strings;
    auto checkbox = scene.backend().createCheckbox(column.get());
    checkbox->setLabel(raw);
    ++strings;
    auto radio = scene.backend().createSelect(column.get(), ui::SelectStyle::Radio);
    radio->setOptions({{.key = std::string{"a"}, .label = raw}, {.key = std::string{"b"}, .label = raw + "2"}});
    strings += 2;
    auto dropdown = scene.backend().createSelect(column.get(), ui::SelectStyle::Dropdown);
    dropdown->setOptions({{.key = std::string{"a"}, .label = raw}, {.key = std::string{"b"}, .label = raw + "2"}});
    strings += 2;
    auto badge = scene.backend().createBadge(column.get());
    badge->setText(raw);
    ++strings;
    auto banner = scene.backend().createBanner(column.get());
    banner->setText(raw);
    banner->setActionLabel(raw);
    strings += 2;
    auto keyValue = scene.backend().createKeyValue(column.get());
    keyValue->setItems({{.label = raw, .value = raw}});
    strings += 2;
    auto panel = scene.backend().createPanel(column.get());
    panel->setTitle(raw);
    ++strings;
    auto collapsible = scene.backend().createCollapsible(column.get());
    collapsible->setTitle(raw);
    ++strings;
    auto tabs = scene.backend().createTabs(column.get());
    tabs->setTabs({raw});
    ++strings;
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    input->setCaption(raw, true);
    input->setErrors({raw});
    strings += 2;
    auto steps = scene.backend().createSteps(column.get());
    steps->setSteps({{.label = raw}});
    ++strings;
    auto empty = scene.backend().createEmptyState(column.get());
    empty->setTitle(raw);
    empty->setText(raw);
    empty->setActionLabel(raw);
    strings += 3;
    auto menu = scene.backend().createMenu(column.get(), ui::MenuStyle::Bar);
    menu->setItems({{.label = raw, .items = {{.label = raw}}}});
    strings += 2;
    auto buttonMenu = scene.backend().createMenu(column.get(), ui::MenuStyle::Button);
    buttonMenu->setTrigger({.label = raw});
    ++strings;
    scene.settle();
    // The popups whose texts exist only while open: the tooltip first, while nothing covers its widget.
    QTest::mouseMove(&scene.window(), Scene::centreOf(Scene::itemOf(*tipped)));
    scene.settle();
    QTest::qWait(800);
    scene.settle();
    auto* const combo = qobject_cast<QQuickItem*>(base(*dropdown).part("control"));
    REQUIRE(combo != nullptr);
    auto* const popup = combo->property("popup").value<QObject*>();
    REQUIRE(popup != nullptr);
    QMetaObject::invokeMethod(popup, "open");
    base(*menu).call("open", QVariant{QVariantList{0}});
    scene.settle();
    QList<QQuickItem const*> found;
    markupTexts(*scene.window().contentItem(), found);
    // Last, and walked on its own: a modal dialog takes the hover from the widgets under it, and the tooltip with it,
    // which Qt closes as the dialog opens or only at the next pointer event, depending on its version.
    auto dialog = scene.backend().createDialog(nullptr);
    dialog->setTitle(raw);
    dialog->setOpen(true);
    ++strings;
    scene.settle();
    QList<QQuickItem const*> withDialog;
    markupTexts(*scene.window().contentItem(), withDialog);
    for (QQuickItem const* const item : std::as_const(withDialog)) {
        if (!found.contains(item)) {
            found.append(item);
        }
    }
    CHECK(found.size() == strings);
    for (QQuickItem const* const item : std::as_const(found)) {
        QString const shown = item->property("text").toString();
        INFO("a Text showing " << shown.toStdString() << " in " << item->parentItem()->metaObject()->className());
        CHECK(item->property("textFormat").toInt() == 0);  // Text.PlainText
        qreal const padding = item->property("leftPadding").toReal() + item->property("rightPadding").toReal();
        CHECK(std::abs(item->property("implicitWidth").toReal() - padding -
                       plainWidth(scene.engine(), shown, item->property("font").value<QFont>())) < 0.5);
    }
}

namespace {

// The warnings Qt logs that name a binding loop, collected while a `BindingLoopWatch` lives.
QStringList& bindingLoops() {
    static QStringList loops;
    return loops;
}

void collectBindingLoops(QtMsgType type, QMessageLogContext const& context, QString const& message) {
    static_cast<void>(context);
    if (type == QtWarningMsg && message.contains(QStringLiteral("Binding loop"))) {
        bindingLoops().append(message);
    }
}

class BindingLoopWatch {
public:
    BindingLoopWatch() : _previous{qInstallMessageHandler(collectBindingLoops)} { bindingLoops().clear(); }
    ~BindingLoopWatch() { qInstallMessageHandler(_previous); }
    BindingLoopWatch(BindingLoopWatch const&) = delete;
    BindingLoopWatch& operator=(BindingLoopWatch const&) = delete;
    BindingLoopWatch(BindingLoopWatch&&) = delete;
    BindingLoopWatch& operator=(BindingLoopWatch&&) = delete;

private:
    QtMessageHandler _previous;
};

}  // namespace

// Mutation: leave the elided text without a tooltip, or let the automatic tooltip win over the node's own; or let a
// one-line text's width read its label's, which depends on what it shows and so on the width the layout derives
// from it (a binding loop Qt 6.8 reports).
TEST_CASE("qt_quick widgets: an elided mono text's tooltip is its full text, and a node's own tooltip wins",
          "[qt_quick]") {
    BindingLoopWatch const loops;
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const elided = scene.backend().createText(column.get());
    elided->setRole(ui::TextRole::Mono);
    elided->setText("S-26-104170-AND-A-LONG-TAIL");
    auto const own = scene.backend().createText(column.get());
    own->setRole(ui::TextRole::Mono);
    own->setText("S-26-104170-AND-A-LONG-TAIL");
    own->setTooltip("Sample");
    auto const fits = scene.backend().createText(column.get());
    fits->setRole(ui::TextRole::Mono);
    fits->setText("S-1");
    scene.settle();
    for (ui::TextWidget* const widget : {elided.get(), own.get(), fits.get()}) {
        // A width narrower than the long text elides it; the short one still fits.
        widget->setLayout({.width = ui::Sizing::fixed(12)});
    }
    scene.settle();
    CHECK(Scene::itemOf(*elided).property("elided").toBool());
    CHECK(Scene::controlOf(*elided).property("lineCount").toInt() == 1);
    CHECK(Scene::itemOf(*elided).property("tooltipText").toString() == QStringLiteral("S-26-104170-AND-A-LONG-TAIL"));
    CHECK(Scene::itemOf(*own).property("tooltipText").toString() == QStringLiteral("Sample"));
    CHECK_FALSE(Scene::itemOf(*fits).property("elided").toBool());
    CHECK(Scene::itemOf(*fits).property("tooltipText").toString().isEmpty());
    INFO("binding loops: " << bindingLoops().join(QLatin1Char('\n')).toStdString());
    CHECK(bindingLoops().isEmpty());
}

// Mutation: ignore `tone` in MorphText (the colour stays the role's), or colour the role's font instead (the font
// stays heading-sized and the colour check passes, so the font check is what keeps the role).
TEST_CASE("qt_quick widgets: a text's tone is its colour whatever its role, and the role keeps its font",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const toned = scene.backend().createText(column.get());
    toned->setText("7");
    toned->setRole(ui::TextRole::Heading);
    toned->setTone(ui::Tone::Err);
    auto const plain = scene.backend().createText(column.get());
    plain->setText("7");
    plain->setRole(ui::TextRole::Heading);
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    QObject const& label = Scene::controlOf(*toned);
    CHECK(label.property("font").value<QFont>() == theme->property("headingFont").value<QFont>());
    CHECK(label.property("color").value<QColor>() == theme->property("error").value<QColor>());
    CHECK(Scene::controlOf(*plain).property("color").value<QColor>() != theme->property("error").value<QColor>());
}

// Mutation: unwrap a mono run's span (it breaks anywhere in the line, and the heights below differ), or drop the
// tone from the run list (the toned run keeps the text colour).
TEST_CASE(
    "qt_quick widgets: a mono run inside a narrow text still wraps with its sentence, and a toned run is "
    "coloured",
    "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const narrow = scene.backend().createText(column.get());
    narrow->setSpans({{.text = "S-26-104170", .mono = true}});
    auto const toned = scene.backend().createText(column.get());
    toned->setSpans({{.text = "x", .tone = ui::Tone::Ok}});
    scene.settle();
    QObject& label = Scene::controlOf(*narrow);
    qreal const oneLine = Scene::controlOf(*toned).property("implicitHeight").toReal();
    label.setProperty("width", 20.0);
    scene.settle();
    CHECK(label.property("implicitHeight").toReal() > oneLine + 1);
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    CHECK(Scene::controlOf(*toned).property("text").toString().contains(
        QStringLiteral("color:") + theme->property("success").value<QColor>().name()));
}

// Mutation: drop `toHtmlEscaped` (the markup run draws as styled `x & y`, narrower); drop the `pre-wrap` span (the
// line feed and the spaces fold); build a mono run without its `font-family` (as wide as the body font).
TEST_CASE("qt_quick widgets: a text's runs are escaped rich text that keeps their characters and faces",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const markup = scene.backend().createText(column.get());
    markup->setSpans({{.text = "<b>x</b> & <i>y</i>"}});
    auto const lines = scene.backend().createText(column.get());
    lines->setSpans({{.text = "a\nb"}});
    auto const line = scene.backend().createText(column.get());
    line->setSpans({{.text = "a"}});
    auto const spaced = scene.backend().createText(column.get());
    spaced->setSpans({{.text = "a     b"}});
    auto const mono = scene.backend().createText(column.get());
    mono->setSpans({{.text = "iiiiiiiiii", .mono = true}});
    auto const body = scene.backend().createText(column.get());
    body->setSpans({{.text = "iiiiiiiiii"}});
    scene.settle();
    auto const widthOf = [](ui::Widget const& widget) {
        return Scene::controlOf(widget).property("implicitWidth").toReal();
    };
    auto const font = Scene::controlOf(*markup).property("font").value<QFont>();
    CHECK(Scene::controlOf(*markup).property("textFormat").toInt() == 1);  // Text.RichText
    CHECK(std::abs(widthOf(*markup) - plainWidth(scene.engine(), QStringLiteral("<b>x</b> & <i>y</i>"), font)) < 1.0);
    CHECK(Scene::itemOf(*markup).property("accessibleName").toString() == QStringLiteral("<b>x</b> & <i>y</i>"));
    CHECK(base(*markup).shownText() == "<b>x</b> & <i>y</i>");
    qreal const lineHeight = Scene::controlOf(*line).property("implicitHeight").toReal();
    CHECK(std::abs(Scene::controlOf(*lines).property("implicitHeight").toReal() - (2 * lineHeight)) < 1.0);
    CHECK(std::abs(widthOf(*spaced) - plainWidth(scene.engine(), QStringLiteral("a     b"), font)) < 1.0);
    // A machine without a fixed-pitch family would draw the mono run in a proportional fallback and measure nothing.
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    QStringList const families = theme->property("monoFamilies").toStringList();
    REQUIRE_FALSE(families.isEmpty());
    REQUIRE(QFontInfo{QFont{families.first()}}.fixedPitch());
    CHECK(widthOf(*mono) > widthOf(*body) + 10);
    // A plain text set after the runs shows as plain text again.
    markup->setText("<b>y</b>");
    scene.settle();
    CHECK(Scene::controlOf(*markup).property("textFormat").toInt() == 0);
    CHECK(Scene::controlOf(*markup).property("text").toString() == QStringLiteral("<b>y</b>"));
}

namespace {

/// Every item named @p name under @p root, depth first.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
void namedItems(QQuickItem const& root, QString const& name, QList<QQuickItem*>& found) {
    for (QQuickItem* const child : root.childItems()) {
        if (child->objectName() == name) {
            found.append(child);
        }
        namedItems(*child, name, found);
    }
}

QList<QQuickItem*> named(QQuickItem const& root, QString const& name) {
    QList<QQuickItem*> found;
    namedItems(root, name, found);
    return found;
}

}  // namespace

// Mutation: ignore `captionsAbove` in MorphKeyValue (the caption sits level with its value, and no rule shows).
TEST_CASE("qt_quick widgets: a stacked key-value puts each caption over its value with a rule between pairs",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const kv = scene.backend().createKeyValue(column.get());
    kv->setCaptionPlacement(ui::CaptionPlacement::Above);
    kv->setItems({{.label = "Serial number", .spans = {{.text = "DEAB-902114", .mono = true}}},
                  {.label = "Containers", .value = "180 needed", .tone = ui::Tone::Err}});
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*kv);
    QList<QQuickItem*> const captions = named(item, QStringLiteral("caption"));
    QList<QQuickItem*> const values = named(item, QStringLiteral("value"));
    REQUIRE(captions.size() == 2);
    REQUIRE(values.size() == 2);
    QPointF const firstValue = values.at(0)->mapToItem(&item, QPointF{0, 0});
    CHECK(captions.at(1)->mapToItem(&item, QPointF{0, 0}).y() > firstValue.y() + values.at(0)->height());
    CHECK(values.at(0)->mapToItem(&item, QPointF{0, 0}).y() >=
          captions.at(0)->mapToItem(&item, QPointF{0, 0}).y() + captions.at(0)->height());
    QList<QQuickItem*> const rules = named(item, QStringLiteral("rule"));
    REQUIRE(rules.size() == 2);
    CHECK(rules.at(0)->isVisible());
    CHECK_FALSE(rules.at(1)->isVisible());
    QObject const* const scheme = item.property("scheme").value<QObject*>();
    REQUIRE(scheme != nullptr);
    CHECK(values.at(1)->property("color").value<QColor>() == scheme->property("error").value<QColor>());
    CHECK(values.at(0)->property("color").value<QColor>() == scheme->property("text").value<QColor>());
    CHECK(values.at(0)->property("textFormat").toInt() == 1);  // the run, as rich text
}

// Mutation: ignore `captionUnits` in MorphKeyValue (the widths follow the captions).
TEST_CASE("qt_quick widgets: a key-value's caption column has the set width and wraps a longer caption",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const kv = scene.backend().createKeyValue(column.get());
    kv->setCaptionWidth(12);
    kv->setItems({{.label = "Lot", .value = "L-1"},
                  {.label = "A caption of well over thirty characters", .value = "v"},
                  {.label = "Serial number", .value = "S"}});
    scene.settle();
    QQuickItem& item = Scene::itemOf(*kv);
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    qreal const unit = theme->property("unitWidth").toReal();
    auto const captionOf = [&item](QString const& text) -> QQuickItem const* {
        for (QQuickItem const* const label : Scene::itemsOf(item, "QQuickText")) {
            if (label->property("text").toString() == text) {
                return label;
            }
        }
        return nullptr;
    };
    QQuickItem const* const lot = captionOf(QStringLiteral("Lot"));
    QQuickItem const* const longest = captionOf(QStringLiteral("A caption of well over thirty characters"));
    QQuickItem const* const serial = captionOf(QStringLiteral("Serial number"));
    REQUIRE(lot != nullptr);
    REQUIRE(longest != nullptr);
    REQUIRE(serial != nullptr);
    CHECK(lot->width() == Catch::Approx(12 * unit).margin(0.5));
    CHECK(longest->width() == Catch::Approx(12 * unit).margin(0.5));
    CHECK(serial->width() == Catch::Approx(12 * unit).margin(0.5));
    // The long caption wraps, and its pair grows to the taller of the caption and the value.
    CHECK(longest->height() > 1.5 * lot->height());
    // The values start at one place whatever the captions.
    QQuickItem const* const value = captionOf(QStringLiteral("L-1"));
    QQuickItem const* const other = captionOf(QStringLiteral("S"));
    REQUIRE(value != nullptr);
    REQUIRE(other != nullptr);
    CHECK(value->mapToItem(&item, QPointF{0, 0}).x() == Catch::Approx(other->mapToItem(&item, QPointF{0, 0}).x()));
    CHECK(value->mapToItem(&item, QPointF{0, 0}).x() == Catch::Approx(14 * unit).margin(1.0));
}

namespace {

/// The first baseline of @p label, in @p item's coordinates.
qreal firstBaselineIn(QQuickItem const& item, QQuickItem const& label) {
    return label.mapToItem(&item, QPointF{0, 0}).y() + label.property("baselineOffset").toReal();
}

}  // namespace

// Mutation: remove `Layout.alignment` from the caption and the value (the caption is centred on a taller value); use
// `Qt.AlignTop` for both (a mono value, drawn smaller than the body text, has its baseline off the caption's).
TEST_CASE("qt_quick widgets: an inline key-value caption sits on its value's first baseline", "[qt_quick]") {
    Scene scene;
    // The gallery's sizes: a mono value is smaller than the body text, so the two faces' baselines differ.
    ui::ThemeValues sizes = ui::themeValues();
    sizes.dimensions.insert_or_assign("font.size.body", 13.0);
    sizes.dimensions.insert_or_assign("font.size.mono", 12.0);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), sizes).empty());
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const kv = scene.backend().createKeyValue(column.get());
    kv->setLayout({.width = ui::Sizing::fixed(20), .height = {}});
    kv->setItems({{.label = "Lot", .spans = {{.text = "L-26-0001 L-26-0002 L-26-0003 L-26-0004", .mono = true}}}});
    scene.settle();
    QQuickItem& item = Scene::itemOf(*kv);
    QQuickItem const* caption = nullptr;
    QQuickItem const* value = nullptr;
    for (QQuickItem const* const label : Scene::itemsOf(item, "QQuickText")) {
        (label->property("text").toString() == QStringLiteral("Lot") ? caption : value) = label;
    }
    REQUIRE(caption != nullptr);
    REQUIRE(value != nullptr);
    // Rich text reports no line count; a value that wraps is taller than the one-line caption.
    REQUIRE(value->height() > 1.5 * caption->height());
    CHECK(firstBaselineIn(item, *caption) == Catch::Approx(firstBaselineIn(item, *value)).margin(0.5));
}

// Mutation: remove `Layout.alignment` from the caption (a caption that wraps to two lines is centred against a
// one-line value).
TEST_CASE("qt_quick widgets: a wrapped caption's first line is on its one-line value's baseline", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const kv = scene.backend().createKeyValue(column.get());
    kv->setCaptionWidth(4);
    kv->setItems({{.label = "Serial number here", .value = "S"}});
    scene.settle();
    QQuickItem& item = Scene::itemOf(*kv);
    QQuickItem const* caption = nullptr;
    QQuickItem const* value = nullptr;
    for (QQuickItem const* const label : Scene::itemsOf(item, "QQuickText")) {
        (label->property("text").toString() == QStringLiteral("S") ? value : caption) = label;
    }
    REQUIRE(caption != nullptr);
    REQUIRE(value != nullptr);
    REQUIRE(caption->property("lineCount").toInt() >= 2);
    CHECK(firstBaselineIn(item, *caption) == Catch::Approx(firstBaselineIn(item, *value)).margin(0.5));
}

// Mutation: put the mark back at the right edge under the caption (its `y` is then the caption's height); bind a
// text's mark to the label's `contentWidth` (its `x` is then after the first, longer line).
TEST_CASE("qt_quick widgets: a required mark follows a caption, or a text's last line", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const captioned = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    captioned->setCaption("Meaning", true);
    captioned->setRequired(true);
    auto const bare = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    bare->setRequired(true);
    auto const text = scene.backend().createText(column.get());
    text->setText("A first line that is the longer one\nshort");
    text->setRequired(true);
    scene.settle();
    QQuickItem& field = Scene::itemOf(*captioned);
    QQuickItem const* const caption = findNamed(field, QStringLiteral("caption"));
    QQuickItem const* const mark = findNamed(field, QStringLiteral("requiredMark"));
    REQUIRE(caption != nullptr);
    REQUIRE(mark != nullptr);
    qreal const space = Scene::itemOf(*captioned).property("markerRoom").toReal() - mark->implicitWidth();
    CHECK(mark->y() == caption->y());
    CHECK(mark->x() >= caption->property("contentWidth").toReal());
    CHECK(mark->x() <= caption->property("contentWidth").toReal() + space + 1);
    CHECK(Scene::controlOf(*captioned).width() == field.width());
    QQuickItem& bareField = Scene::itemOf(*bare);
    QQuickItem const* const bareMark = findNamed(bareField, QStringLiteral("requiredMark"));
    REQUIRE(bareMark != nullptr);
    CHECK(std::abs(bareMark->x() + bareMark->width() - bareField.width()) < 1);
    QQuickItem& textItem = Scene::itemOf(*text);
    QQuickItem const* const textMark = findNamed(textItem, QStringLiteral("requiredMark"));
    QQuickItem const& label = Scene::controlOf(*text);
    REQUIRE(textMark != nullptr);
    qreal const lineHeight = label.property("contentHeight").toReal() / 2;
    CHECK(textMark->y() >= lineHeight - 1);
    CHECK(textMark->x() < label.property("contentWidth").toReal() / 2);
    CHECK(textMark->x() > 0);
}

// Mutation: leave `announcedUnit` out of MorphField's accessible description (it then ends with the description).
TEST_CASE("qt_quick widgets: a text input announces its unit after its description", "[qt_quick]") {
    Scene scene;
    auto const input = scene.backend().createTextInput(nullptr, ui::TextInputMode::SingleLine);
    input->setUnit("°C");
    input->setDescription("Required range 2–8 °C");
    scene.settle();
    QString const declared = Scene::itemOf(*input).property("accessibleDescription").toString();
    CHECK(declared == QStringLiteral("Required range 2–8 °C\n°C"));
}

// Mutation: leave `captionHint` out of MorphField (no label named "captionHint"), or place it before the mark (it
// starts left of the mark's end).
TEST_CASE("qt_quick widgets: a caption's hint follows its required mark, and only while a caption is drawn",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    // The hint arrives before the caption, as the mount applies a node's properties: it must still get its room.
    input->setCaptionHint("2\u20138 \u00b0C");
    input->setCaption("Temperature on arrival", true);
    input->setRequired(true);
    auto const bare = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    bare->setCaption("Temperature on arrival", false);
    bare->setCaptionHint("2\u20138 \u00b0C");
    scene.settle();
    QQuickItem& field = Scene::itemOf(*input);
    QQuickItem const* const mark = findNamed(field, QStringLiteral("requiredMark"));
    QQuickItem const* const hint = findNamed(field, QStringLiteral("captionHint"));
    REQUIRE(mark != nullptr);
    REQUIRE(hint != nullptr);
    CHECK(hint->isVisible());
    CHECK(hint->property("text").toString() == QStringLiteral("\u00b7 2\u20138 \u00b0C"));
    CHECK(hint->x() >= mark->x() + mark->width());
    CHECK(std::abs(hint->y() - mark->y()) < 1);
    CHECK(hint->x() + hint->width() <= field.width() + 1);
    // It has room to draw whole: a width of zero would elide it to nothing.
    CHECK(hint->width() > 0);
    CHECK_FALSE(hint->property("truncated").toBool());
    CHECK(hint->property("contentWidth").toDouble() > 0);
    // A field without a hint draws none: its hint label is not made, or is hidden.
    QQuickItem const* const hidden = findNamed(Scene::itemOf(*bare), QStringLiteral("captionHint"));
    CHECK((hidden == nullptr || !hidden->isVisible()));
    input->setCaptionHint("");
    scene.settle();
    CHECK_FALSE(hint->isVisible());
}

// Mutation: draw a quiet badge's text in the tone's colour, or its border in the tone's outline colour.
TEST_CASE("qt_quick widgets: a quiet badge is outlined in the control border with the muted text, whatever its tone",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const routine = scene.backend().createBadge(column.get());
    routine->setTone(ui::Tone::Err);
    routine->setText("Routine");
    routine->setStyle(ui::BadgeStyle::Quiet);
    scene.window().resize(300, 200);
    scene.settle();
    QObject const* const scheme = Scene::itemOf(*routine).property("scheme").value<QObject*>();
    REQUIRE(scheme != nullptr);
    QQuickItem const* const fill = findNamed(Scene::itemOf(*routine), QStringLiteral("fill"));
    REQUIRE(fill != nullptr);
    CHECK(fill->property("color").value<QColor>() == scheme->property("surface").value<QColor>());
    CHECK(fill->property("border").value<QObject*>()->property("color").value<QColor>() ==
          scheme->property("controlBorder").value<QColor>());
    QQuickItem const* const label = findNamed(Scene::itemOf(*routine), QStringLiteral("label"));
    REQUIRE(label != nullptr);
    CHECK(label->property("color").value<QColor>() == scheme->property("muted").value<QColor>());
}

// Mutation: map DangerOutline to Danger in ButtonImpl::setEmphasis (the fill then reads the error colour).
TEST_CASE("qt_quick widgets: a danger outlined button, an outline badge, and a stretched segmented select",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const reject = scene.backend().createButton(column.get());
    reject->setLabel("Reject");
    reject->setEmphasis(ui::ButtonEmphasis::DangerOutline);
    auto const stat = scene.backend().createBadge(column.get());
    stat->setTone(ui::Tone::Err);
    stat->setText("STAT");
    stat->setStyle(ui::BadgeStyle::Outline);
    auto const show = scene.backend().createSelect(column.get(), ui::SelectStyle::Segmented);
    show->setLayout({.width = ui::Sizing::stretch(1), .height = {}});
    show->setOptions(
        {{.key = std::string{"all"}, .label = "All 24"}, {.key = std::string{"flagged"}, .label = "Flagged 2"}});
    show->setSelected(std::string{"all"});
    scene.window().resize(300, 600);
    scene.settle();
    QObject const* const scheme = Scene::itemOf(*reject).property("scheme").value<QObject*>();
    REQUIRE(scheme != nullptr);
    auto const surface = scheme->property("surface").value<QColor>();
    auto const error = scheme->property("error").value<QColor>();
    CHECK(Scene::itemOf(*reject).property("fill").value<QColor>() == surface);
    QList<QQuickItem*> const buttons = Scene::itemsOf(Scene::itemOf(*reject), "QQuickButton");
    REQUIRE_FALSE(buttons.isEmpty());
    auto const* const content = buttons.front()->property("contentItem").value<QQuickItem*>();
    REQUIRE(content != nullptr);
    CHECK(content->property("color").value<QColor>() == error);
    QQuickItem const* const fill = findNamed(Scene::itemOf(*stat), QStringLiteral("fill"));
    REQUIRE(fill != nullptr);
    CHECK(fill->property("color").value<QColor>() == surface);
    CHECK(fill->property("border").value<QObject*>()->property("color").value<QColor>() ==
          scheme->property("errorBorder").value<QColor>());
    QList<QQuickItem*> const segments = named(Scene::itemOf(*show), QStringLiteral("segment"));
    REQUIRE(segments.size() == 2);
    CHECK(std::abs(segments.at(0)->width() - segments.at(1)->width()) <= 1);
    CHECK(segments.at(0)->width() > 100);
}

// Mutation: leave the content column outside the `Button` (the press on the third line then reaches nothing).
TEST_CASE("qt_quick widgets: a list entry's content fills the entry, and a press anywhere on it clicks the entry",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const item = scene.backend().createButton(column.get());
    item->setLabel("WS-2026-0412, 2 h");
    item->setStyle(ui::ButtonStyle::Item);
    item->setSelected(true);
    int clicks = 0;
    item->setOnClick([&clicks] { ++clicks; });
    auto const lines = scene.backend().createStack(&item->content(), ui::Axis::Vertical);
    auto const first = scene.backend().createText(lines.get());
    first->setText("WS-2026-0412");
    auto const second = scene.backend().createText(lines.get());
    second->setText("Assay");
    auto const third = scene.backend().createText(lines.get());
    third->setText("Tags");
    scene.settle();
    QQuickItem& entry = Scene::itemOf(*item);
    QList<QQuickItem*> const buttons = Scene::itemsOf(entry, "QQuickButton");
    REQUIRE_FALSE(buttons.isEmpty());
    auto const* const background = buttons.front()->property("background").value<QQuickItem*>();
    REQUIRE(background != nullptr);
    CHECK(background->height() == entry.height());
    CHECK(entry.height() >= 3 * Scene::itemOf(*first).height());
    CHECK(Scene::itemOf(*third).isVisible());
    CHECK(entry.property("accessibleName").toString() == QStringLiteral("WS-2026-0412, 2 h"));
    scene.click(Scene::itemOf(*third));
    CHECK(clicks == 1);
}

// Mutation: keep the QML string builder for a calendar day (the calendar then writes `2026-10-26 10:00`).
TEST_CASE("qt_quick widgets: a date input with a pattern shows, reads and picks in it", "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const input = scene.backend().createDateTimeInput(column.get(), ui::DateMode::DateTime, 0);
    auto const other = scene.backend().createButton(column.get());
    std::vector<std::optional<morph::time::Timestamp>> changes;
    input->setOnChange([&changes](std::optional<morph::time::Timestamp> value) { changes.push_back(value); });
    input->setPattern("dd-MMM-yyyy HH:mm");
    input->setValue(
        morph::time::Timestamp{DateTime{year{2026}, month{10}, day{24}, hours{9}, minutes{41}, seconds{0}}});
    scene.settle();
    CHECK(base(*input).shownText() == "24-Oct-2026 09:41");
    CHECK(Scene::controlOf(*input).property("placeholderText").toString() == QStringLiteral("dd-mmm-yyyy hh:mm"));
    scene.click(Scene::controlOf(*input));
    scene.standardKey(QKeySequence::SelectAll);
    scene.enter(QStringLiteral("25-Oct-2026 10:00"));
    scene.click(Scene::itemOf(*other));
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.back().has_value());
    CHECK(changes.back()->value->toIso8601() == "2026-10-25T10:00:00.000Z");
    QQuickItem const* const button = findNamed(Scene::itemOf(*input), QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    scene.click(*button);
    QQuickItem const* const cell = findNamed(*scene.window().contentItem(), QStringLiteral("day_2026-9-26"));
    REQUIRE(cell != nullptr);
    scene.click(*cell);
    REQUIRE(changes.size() == 2);
    CHECK(base(*input).shownText() == "26-Oct-2026 10:00");
    CHECK(changes.back()->value->toIso8601() == "2026-10-26T10:00:00.000Z");
}

// Mutation: show the typed ISO text as it is (the field keeps ISO beside a pattern).
TEST_CASE("qt_quick widgets: a date input with a pattern also reads ISO text and shows it in the pattern",
          "[qt_quick]") {
    CHECK(detail::parseDateTime(QStringLiteral("2026-11-13 15:05"), ui::DateMode::DateTime, 0, "dd.MM.yyyy HH:mm")
              ->toIso8601() == "2026-11-13T15:05:00.000Z");
    CHECK(detail::parseDateTime(QStringLiteral("13.11.2026 15:05"), ui::DateMode::DateTime, 0, "dd.MM.yyyy HH:mm")
              ->toIso8601() == "2026-11-13T15:05:00.000Z");
    CHECK(detail::parseDateTime(QStringLiteral("2026-11-13"), ui::DateMode::Date, 0, "dd.MM.yyyy")->toIso8601() ==
          "2026-11-13T00:00:00.000Z");
    CHECK_FALSE(detail::parseDateTime(QStringLiteral("13/11/2026"), ui::DateMode::Date, 0, "dd.MM.yyyy").has_value());
    CHECK_FALSE(detail::parseDateTime(QStringLiteral("2026-13-45"), ui::DateMode::Date, 0, "dd.MM.yyyy").has_value());

    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const input = scene.backend().createDateTimeInput(column.get(), ui::DateMode::DateTime, 0);
    auto const other = scene.backend().createButton(column.get());
    std::vector<std::optional<morph::time::Timestamp>> changes;
    input->setOnChange([&changes](std::optional<morph::time::Timestamp> value) { changes.push_back(value); });
    input->setPattern("dd.MM.yyyy HH:mm");
    scene.settle();
    scene.click(Scene::controlOf(*input));
    scene.enter(QStringLiteral("2026-11-13 15:05"));
    scene.click(Scene::itemOf(*other));
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.back().has_value());
    CHECK(changes.back()->value->toIso8601() == "2026-11-13T15:05:00.000Z");
    CHECK(base(*input).shownText() == "13.11.2026 15:05");

    // Text in neither form is refused: no change, and the field shows its value again.
    scene.click(Scene::controlOf(*input));
    scene.standardKey(QKeySequence::SelectAll);
    scene.enter(QStringLiteral("13/11/2026 16:00"));
    scene.click(Scene::itemOf(*other));
    CHECK(changes.size() == 1);
    CHECK(base(*input).shownText() == "13.11.2026 15:05");
}

namespace {

// The items named @p name below @p root in the visual tree, in the order the model made them, left to right.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
void collectNamed(QQuickItem& item, QString const& name, QList<QQuickItem*>& found) {
    for (QQuickItem* const child : item.childItems()) {
        if (child->objectName() == name && child->isVisible()) {
            found.append(child);
        }
        collectNamed(*child, name, found);
    }
}

QList<QQuickItem*> namedItems(QQuickItem& root, char const* name) {
    QList<QQuickItem*> found;
    collectNamed(root, QString::fromUtf8(name), found);
    std::ranges::sort(found, [](QQuickItem const* left, QQuickItem const* right) {
        return left->mapToScene(QPointF{}).x() < right->mapToScene(QPointF{}).x();
    });
    return found;
}

QColor colorOf(QObject& item, char const* property) {
    return QQmlProperty{&item, QString::fromUtf8(property)}.read().value<QColor>();
}

}  // namespace

TEST_CASE("qt_quick widgets: steps are numbered circles joined by connectors that share the width", "[qt_quick]") {
    Scene scene;
    scene.window().resize(600, 200);
    auto steps = scene.backend().createSteps(nullptr);
    steps->setSteps({{.label = "Product", .state = ui::StepState::Done},
                     {.label = "Conditions", .state = ui::StepState::Active},
                     {.label = "Tests", .state = ui::StepState::Pending},
                     {.label = "Review", .state = ui::StepState::Pending}});
    steps->setCurrent(1);
    steps->setLabelled(false);
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    auto const accent = theme->property("accent").value<QColor>();
    auto const controlBorder = theme->property("controlBorder").value<QColor>();
    QQuickItem& indicator = Scene::itemOf(*steps);

    auto const circles = namedItems(indicator, "circle");
    REQUIRE(circles.size() == 4);
    int filled = 0;
    int accentOutlined = 0;
    int plainOutlined = 0;
    for (QQuickItem* const circle : circles) {
        if (colorOf(*circle, "color") == accent) {
            ++filled;
        }
        QColor const outline = colorOf(*circle, "border.color");
        accentOutlined += outline == accent ? 1 : 0;
        plainOutlined += outline == controlBorder ? 1 : 0;
    }
    // The done circle is filled and outlined in the accent; the current one is outlined in it with an empty fill.
    CHECK(filled == 1);
    CHECK(accentOutlined == 2);
    CHECK(plainOutlined == 2);
    auto const marks = namedItems(indicator, "mark");
    REQUIRE(marks.size() == 4);
    CHECK(marks.at(1)->property("text").toString() == QStringLiteral("2"));
    CHECK(colorOf(*marks.at(1), "color") == accent);
    CHECK(marks.at(0)->property("text").toString() == QStringLiteral("✓"));

    auto const connectors = namedItems(indicator, "connector");
    REQUIRE(connectors.size() == 3);
    CHECK(connectors.at(0)->width() > 0);
    CHECK(std::abs(connectors.at(0)->width() - connectors.at(1)->width()) <= 1.0);
    CHECK(std::abs(connectors.at(1)->width() - connectors.at(2)->width()) <= 1.0);
    CHECK(colorOf(*connectors.at(0), "color") == accent);
    CHECK(colorOf(*connectors.at(1), "color") == controlBorder);
    // The connectors take the spare width, so the last circle ends where the indicator does.
    QQuickItem const& last = *circles.back();
    double const lastRight = last.mapToItem(&indicator, QPointF{last.width(), 0}).x();
    CHECK(std::abs(lastRight - indicator.width()) < 1.0);
}

TEST_CASE("qt_quick widgets: an unlabelled steps indicator names each step by its label and state", "[qt_quick]") {
    Scene scene;
    auto steps = scene.backend().createSteps(nullptr);
    steps->setSteps({{.label = "Product", .state = ui::StepState::Done},
                     {.label = "Conditions", .state = ui::StepState::Active},
                     {.label = "Tests", .state = ui::StepState::Pending}});
    steps->setCurrent(1);
    steps->setLabelled(false);
    scene.settle();
    auto const cells = namedItems(Scene::itemOf(*steps), "step");
    REQUIRE(cells.size() == 3);
    bool const wasActive = QAccessible::isActive();
    QAccessible::setActive(true);
    QAccessibleInterface const* const done = QAccessible::queryAccessibleInterface(cells.at(0));
    QAccessibleInterface const* const current = QAccessible::queryAccessibleInterface(cells.at(1));
    QAccessibleInterface const* const upcoming = QAccessible::queryAccessibleInterface(cells.at(2));
    REQUIRE(done != nullptr);
    REQUIRE(current != nullptr);
    REQUIRE(upcoming != nullptr);
    CHECK(done->text(QAccessible::Name) == QStringLiteral("Product, done"));
    CHECK(current->text(QAccessible::Name) == QStringLiteral("Conditions, current"));
    CHECK(upcoming->text(QAccessible::Name) == QStringLiteral("Tests"));
    QAccessibleInterface const* const list = QAccessible::queryAccessibleInterface(&Scene::itemOf(*steps));
    REQUIRE(list != nullptr);
    CHECK(list->text(QAccessible::Name) == QStringLiteral("Conditions"));
    CHECK(list->role() == QAccessible::List);
    QAccessible::setActive(wasActive);
}

namespace {

/// The background item of the control a button or a button-style menu draws.
QQuickItem const& controlBackground(QQuickItem const& item) {
    auto const* const control = item.property("focusTarget").value<QQuickItem*>();
    REQUIRE(control != nullptr);
    auto const* const background = control->property("background").value<QQuickItem*>();
    REQUIRE(background != nullptr);
    return *background;
}

QObject* themeOf(Scene& scene) {
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    return theme;
}

}  // namespace

// Mutation: draw `square` as `default` (the button is eight units wide, with the normal padding and weight).
TEST_CASE(
    "qt_quick widgets: a square button is as wide as it is tall, with the control's corners and a strong caption",
    "[qt_quick]") {
    Scene scene;
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues()).empty());
    scene.window().resize(400, 200);
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto const square = scene.backend().createButton(row.get());
    square->setLabel("\xE2\x80\xB9");
    square->setShape(ui::ControlShape::Square);
    auto const plain = scene.backend().createButton(row.get());
    plain->setLabel("\xE2\x80\xB9");
    scene.settle();
    QObject const* const theme = themeOf(scene);
    QQuickItem& item = Scene::itemOf(*square);
    double const target = theme->property("targetHeight").toReal();
    CHECK(item.height() == target);
    CHECK(item.width() == target);
    CHECK(Scene::itemOf(*plain).width() > target);
    QQuickItem const& background = controlBackground(item);
    CHECK(background.property("radius").toReal() == theme->property("radiusControl").toReal());
    QList<QQuickItem*> const texts = Scene::itemsOf(item, "QQuickText");
    REQUIRE_FALSE(texts.isEmpty());
    auto const font = texts.front()->property("font").value<QFont>();
    CHECK(font.pixelSize() == static_cast<int>(std::lround(theme->property("bodyPixels").toReal())));
    CHECK(font.weight() == static_cast<QFont::Weight>(theme->property("strongWeight").toInt()));
    auto const normal = Scene::itemsOf(Scene::itemOf(*plain), "QQuickText").front()->property("font").value<QFont>();
    CHECK(normal.weight() != font.weight());
}

// Mutation: drop the `!root.enabled` branch of MorphButton's `palette.buttonText` (the label keeps the enabled
// colour), or `disabled` from MorphButtonBackground (the fill and outline stay the enabled ones).
TEST_CASE("qt_quick widgets: a disabled button draws in the theme's disabled colours, whatever its emphasis",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(600, 200);
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    struct Case {
        ui::ButtonEmphasis emphasis;
        bool framed;
    };
    std::vector<std::unique_ptr<ui::ButtonWidget>> enabled;
    std::vector<std::unique_ptr<ui::ButtonWidget>> disabled;
    std::vector<Case> const cases{{.emphasis = ui::ButtonEmphasis::Normal, .framed = true},
                                  {.emphasis = ui::ButtonEmphasis::Primary, .framed = true},
                                  {.emphasis = ui::ButtonEmphasis::Danger, .framed = true},
                                  {.emphasis = ui::ButtonEmphasis::DangerOutline, .framed = true},
                                  {.emphasis = ui::ButtonEmphasis::Ghost, .framed = false}};
    for (Case const& one : cases) {
        for (bool const off : {false, true}) {
            auto button = scene.backend().createButton(row.get());
            button->setLabel("Load 25 more");
            button->setEmphasis(one.emphasis);
            button->setEnabled(!off);
            (off ? disabled : enabled).push_back(std::move(button));
        }
    }
    scene.settle();
    QObject const* const theme = themeOf(scene);
    auto const disabledText = theme->property("disabledText").value<QColor>();
    auto const disabledFill = theme->property("disabledFill").value<QColor>();
    auto const disabledBorder = theme->property("disabledBorder").value<QColor>();
    auto const labelColor = [](ui::ButtonWidget& button) {
        QList<QQuickItem*> const texts = Scene::itemsOf(Scene::itemOf(button), "QQuickText");
        REQUIRE_FALSE(texts.isEmpty());
        return texts.front()->property("color").value<QColor>();
    };
    for (std::size_t index = 0; index < cases.size(); ++index) {
        INFO("emphasis " << index);
        CHECK(labelColor(*disabled.at(index)) == disabledText);
        CHECK(labelColor(*enabled.at(index)) != disabledText);
        QQuickItem const& background = controlBackground(Scene::itemOf(*disabled.at(index)));
        if (cases.at(index).framed) {
            CHECK(background.property("color").value<QColor>() == disabledFill);
            CHECK(background.property("border").value<QObject*>()->property("color").value<QColor>() ==
                  disabledBorder);
        } else {
            CHECK(background.property("color").value<QColor>().alpha() == 0);
        }
    }
}

// Mutation: read `Theme.strongWeight` for a filled caption again (the weight stays 700 whatever the token).
TEST_CASE("qt_quick widgets: a filled button's caption takes font.weight.button, apart from the strong weight",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto const save = scene.backend().createButton(row.get());
    save->setLabel("Save");
    save->setEmphasis(ui::ButtonEmphasis::Primary);
    auto const heading = scene.backend().createText(row.get());
    heading->setText("Heading");
    heading->setRole(ui::TextRole::Heading);
    auto const tokens = ui::parseTokens(
        R"({"font": {"weight": {"$type": "fontWeight", "button": {"$value": 500}, "strong": {"$value": 800}}}})");
    REQUIRE(tokens);
    auto const resolved = ui::resolveTokens({&*tokens});
    REQUIRE(resolved);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(*resolved)).empty());
    scene.settle();
    QObject const* const theme = themeOf(scene);
    CHECK(theme->property("buttonWeight").toInt() == 500);
    CHECK(theme->property("strongWeight").toInt() == 800);
    QList<QQuickItem*> const texts = Scene::itemsOf(Scene::itemOf(*save), "QQuickText");
    REQUIRE_FALSE(texts.isEmpty());
    // Each weight is the nearest upright one of the platform font, which is the weight itself where it has that face.
    std::vector<int> const upright =
        morph::qt_quick::detail::uprightWeightsOf({QFontDatabase::systemFont(QFontDatabase::GeneralFont).family()});
    CHECK(static_cast<int>(texts.front()->property("font").value<QFont>().weight()) ==
          morph::qt_quick::detail::uprightWeight(upright, 500));
    CHECK(static_cast<int>(Scene::controlOf(*heading).property("font").value<QFont>().weight()) ==
          morph::qt_quick::detail::uprightWeight(upright, 800));
}

// Mutation: ignore `Theme.iconOnlySquare` in the menu's trigger.
TEST_CASE("qt_quick widgets: under shape.iconOnly an icon-only menu trigger is square, and otherwise is not",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto const more = scene.backend().createMenu(row.get(), ui::MenuStyle::Button);
    more->setTrigger({.label = "", .icon = "more", .emphasis = ui::ButtonEmphasis::Ghost});
    more->setItems({{.label = "Open"}});
    auto const labelled = scene.backend().createMenu(row.get(), ui::MenuStyle::Button);
    labelled->setTrigger({.label = "Actions", .icon = "more", .emphasis = ui::ButtonEmphasis::Ghost});
    labelled->setItems({{.label = "Open"}});
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues()).empty());
    scene.settle();
    QQuickItem const& trigger = Scene::itemOf(*more);
    CHECK(trigger.width() < trigger.height());

    auto const tokens = ui::parseTokens(R"({"shape": {"iconOnly": {"$type": "keyword", "$value": "square"}}})");
    REQUIRE(tokens);
    auto const resolved = ui::resolveTokens({&*tokens});
    REQUIRE(resolved);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(*resolved)).empty());
    scene.settle();
    CHECK(trigger.width() == trigger.height());
    CHECK(Scene::itemOf(*labelled).width() > Scene::itemOf(*labelled).height());
}

// Mutation: map role 10 to the body font in MorphText (the size check fails), or to the text colour (the colour
// check).
TEST_CASE("qt_quick widgets: a caption text is the caption size, regular and muted", "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const caption = scene.backend().createText(column.get());
    caption->setText("Needs a reason");
    caption->setRole(ui::TextRole::Caption);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues()).empty());
    scene.settle();
    QObject const* const theme = themeOf(scene);
    auto const font = Scene::controlOf(*caption).property("font").value<QFont>();
    CHECK(font.pixelSize() == static_cast<int>(std::lround(theme->property("captionPixels").toReal())));
    CHECK(font.pixelSize() != static_cast<int>(std::lround(theme->property("bodyPixels").toReal())));
    CHECK(font.weight() == QFont::Normal);
    QObject const* const scheme = Scene::itemOf(*caption).property("scheme").value<QObject*>();
    REQUIRE(scheme != nullptr);
    CHECK(Scene::controlOf(*caption).property("color").value<QColor>() == scheme->property("muted").value<QColor>());
}

// Mutation: map role 11 to the body font in MorphText (the size check fails: the default theme's caption is 11 px
// against the body's 12), or to the muted colour (the colour check).
TEST_CASE("qt_quick widgets: a label text is the caption size, regular and in the text colour", "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const label = scene.backend().createText(column.get());
    label->setText("Sample type");
    label->setRole(ui::TextRole::Label);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues()).empty());
    scene.settle();
    QObject const* const theme = themeOf(scene);
    auto const font = Scene::controlOf(*label).property("font").value<QFont>();
    CHECK(font.pixelSize() == static_cast<int>(std::lround(theme->property("captionPixels").toReal())));
    CHECK(font.pixelSize() != static_cast<int>(std::lround(theme->property("bodyPixels").toReal())));
    CHECK(font.weight() == QFont::Normal);
    QObject const* const scheme = Scene::itemOf(*label).property("scheme").value<QObject*>();
    REQUIRE(scheme != nullptr);
    CHECK(Scene::controlOf(*label).property("color").value<QColor>() == scheme->property("text").value<QColor>());
    CHECK(Scene::controlOf(*label).property("color").value<QColor>() != scheme->property("muted").value<QColor>());
}

// Mutation: measure a strong run in `Theme.strongFont` and a mono run in `Theme.monoFont` again (their sizes are the
// body's and the mono token's, so a heading or a caption holding either is measured at the wrong size).
TEST_CASE("qt_quick widgets: a run is measured in the face and at the size it is drawn in", "[qt_quick]") {
    for (auto const role : {ui::TextRole::Heading, ui::TextRole::Caption, ui::TextRole::Normal}) {
        for (int kind = 0; kind < 3; ++kind) {
            Scene scene;
            scene.window().resize(900, 300);
            // A concrete fixed-pitch family: the markup's generic `monospace` is resolved by the rich text, not by a
            // font built in QML.
            QString fixedFamily;
            for (QString const& family : QFontDatabase::families()) {
                // A family Qt substitutes for another does not count: the theme reports it as not installed.
                if (QFontDatabase::isFixedPitch(family) && QFontInfo{QFont{family}}.family() == family) {
                    fixedFamily = family;
                    break;
                }
            }
            REQUIRE_FALSE(fixedFamily.isEmpty());
            ui::ThemeValues values = ui::themeValues();
            values.families.insert_or_assign("font.mono", std::vector<std::string>{fixedFamily.toStdString()});
            REQUIRE(morph::qt_quick::applyTheme(scene.engine(), values).empty());
            auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
            auto const text = scene.backend().createText(row.get());
            text->setLayout({.width = ui::Sizing::fixed(80)});
            text->setSpans({{.text = "Assay 95.0 to 105.0 HPLC-02", .strong = kind == 1, .mono = kind == 2}});
            text->setRole(role);
            QQuickItem& item = Scene::itemOf(*text);
            item.setProperty("singleLine", true);
            scene.settle();
            QObject const* const theme = themeOf(scene);
            auto const label = Scene::controlOf(*text).property("font").value<QFont>();
            // What the markup draws: the run at the label's size, in the strong weight for a strong run and in the
            // mono families for a mono one.
            QFont drawn = label;
            if (kind == 1) {
                drawn.setWeight(theme->property("strongFont").value<QFont>().weight());
            } else if (kind == 2) {
                drawn = QFont{};
                drawn.setFamilies(theme->property("monoFamilies").toStringList());
                drawn.setPixelSize(label.pixelSize());
                drawn.setWeight(label.weight());
            }
            qreal const expected =
                QFontMetricsF{drawn}.horizontalAdvance(QStringLiteral("Assay 95.0 to 105.0 HPLC-02"));
            INFO("role " << static_cast<int>(role) << ", run kind " << kind << ", label size " << label.pixelSize());
            REQUIRE_FALSE(item.property("elided").toBool());
            CHECK(item.implicitWidth() == Catch::Approx(expected).margin(1.5));
        }
    }
}

// Mutation: read `Theme.bodyFont` for a stacked caption again (its size is the body's).
TEST_CASE("qt_quick widgets: a stacked key-value caption is the caption size, an inline one the body size",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const stacked = scene.backend().createKeyValue(column.get());
    stacked->setCaptionPlacement(ui::CaptionPlacement::Above);
    stacked->setItems({{.label = "Serial", .value = "S"}});
    auto const inlined = scene.backend().createKeyValue(column.get());
    inlined->setItems({{.label = "Lot", .value = "L"}});
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues()).empty());
    scene.settle();
    QObject const* const theme = themeOf(scene);
    auto const fontOfLabel = [](QQuickItem const* label) { return label->property("font").value<QFont>(); };
    QList<QQuickItem*> const captions = named(Scene::itemOf(*stacked), QStringLiteral("caption"));
    REQUIRE(captions.size() == 1);
    CHECK(fontOfLabel(captions.front()).pixelSize() ==
          static_cast<int>(std::lround(theme->property("captionPixels").toReal())));
    QQuickItem const* inlineCaption = nullptr;
    for (QQuickItem const* const label : Scene::itemsOf(Scene::itemOf(*inlined), "QQuickText")) {
        if (label->property("text").toString() == QStringLiteral("Lot")) {
            inlineCaption = label;
        }
    }
    REQUIRE(inlineCaption != nullptr);
    CHECK(fontOfLabel(inlineCaption) == theme->property("bodyFont").value<QFont>());
    CHECK(fontOfLabel(inlineCaption) != fontOfLabel(captions.front()));
}

// Mutation: draw an overline as a section whatever the token (the size check fails).
TEST_CASE(
    "qt_quick widgets: an overline is small, strong, muted capitals under font.overline.case, and a section otherwise",
    "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const overline = scene.backend().createText(column.get());
    overline->setText("Record type");
    overline->setRole(ui::TextRole::Overline);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues()).empty());
    scene.settle();
    QObject const* const theme = themeOf(scene);
    auto const labelFont = [&] { return Scene::controlOf(*overline).property("font").value<QFont>(); };
    auto const strong = theme->property("strongFont").value<QFont>();
    CHECK(labelFont().pixelSize() == strong.pixelSize());
    CHECK(labelFont().weight() == strong.weight());
    CHECK(labelFont().capitalization() == QFont::MixedCase);

    auto const tokens =
        ui::parseTokens(R"({"font": {"overline": {"case": {"$type": "keyword", "$value": "uppercase"}}}})");
    REQUIRE(tokens);
    auto const resolved = ui::resolveTokens({&*tokens});
    REQUIRE(resolved);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(*resolved)).empty());
    scene.settle();
    QFont const font = labelFont();
    CHECK(font.pixelSize() == static_cast<int>(std::lround(theme->property("smallPixels").toReal())));
    CHECK(font.weight() == static_cast<QFont::Weight>(theme->property("strongWeight").toInt()));
    CHECK(font.capitalization() == QFont::AllUppercase);
    CHECK(font.letterSpacing() > 0.0);
    CHECK(Scene::controlOf(*overline).property("color").value<QColor>() == theme->property("muted").value<QColor>());
    bool const wasActive = QAccessible::isActive();
    QAccessible::setActive(true);
    QAccessibleInterface const* const node = QAccessible::queryAccessibleInterface(&Scene::itemOf(*overline));
    REQUIRE(node != nullptr);
    CHECK(node->text(QAccessible::Name) == QStringLiteral("Record type"));
    QAccessible::setActive(wasActive);
}

// Mutation: draw `MorphField`'s caption in `Theme.captionFont` again (the input's caption stays mixed case), or the
// label role in it (the label text does).
TEST_CASE("qt_quick widgets: a field caption and a label text are small capitals under field.caption.case",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 200);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const label = scene.backend().createText(column.get());
    label->setText("Operator");
    label->setRole(ui::TextRole::Label);
    auto const note = scene.backend().createText(column.get());
    note->setText("A note");
    note->setRole(ui::TextRole::Caption);
    auto const input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    input->setCaption("Sampled by", true);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues()).empty());
    scene.settle();
    QObject const* const theme = themeOf(scene);
    auto const labelFont = [&](ui::TextWidget const& text) {
        return Scene::controlOf(text).property("font").value<QFont>();
    };
    auto const inputCaption = [&]() -> QQuickItem const* {
        return Scene::itemOf(*input).findChild<QQuickItem*>(QStringLiteral("caption"));
    };
    REQUIRE(inputCaption() != nullptr);
    auto const captionFont = theme->property("captionFont").value<QFont>();
    CHECK(labelFont(*label) == captionFont);
    CHECK(inputCaption()->property("font").value<QFont>() == captionFont);

    auto const tokens =
        ui::parseTokens(R"({"field": {"caption": {"case": {"$type": "keyword", "$value": "uppercase"}}}})");
    REQUIRE(tokens);
    auto const resolved = ui::resolveTokens({&*tokens});
    REQUIRE(resolved);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(*resolved)).empty());
    scene.settle();
    for (QFont const& font : {labelFont(*label), inputCaption()->property("font").value<QFont>()}) {
        CHECK(font.pixelSize() == static_cast<int>(std::lround(theme->property("smallPixels").toReal())));
        CHECK(font.weight() == static_cast<QFont::Weight>(theme->property("strongWeight").toInt()));
        CHECK(font.capitalization() == QFont::AllUppercase);
        CHECK(font.letterSpacing() > 0.0);
    }
    // A note under a control is a caption role, not a field's caption.
    CHECK(labelFont(*note) == captionFont);
    CHECK(inputCaption()->property("text").toString() == QStringLiteral("Sampled by"));
}

namespace {

/// The first item named @p name under @p root, depth first; null when there is none.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
QQuickItem* firstNamed(QQuickItem const& root, QString const& name) {
    for (QQuickItem* const child : root.childItems()) {
        if (child->objectName() == name) {
            return child;
        }
        if (QQuickItem* const found = firstNamed(*child, name)) {
            return found;
        }
    }
    return nullptr;
}

/// A theme property read as a number.
qreal themeNumber(Scene& scene, char const* property) {
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    return theme->property(property).toReal();
}

}  // namespace

// Mutation: keep the style's vertical padding around the box (+12 px), or keep the indicator at `unitHeight` on
// compact.
TEST_CASE("qt_quick widgets: a check box has no padding of its own, and its box is half the touch height on compact",
          "[qt_quick]") {
    Scene scene;
    auto box = scene.backend().createCheckbox(nullptr);
    box->setLabel("Agree");
    scene.settle();
    QQuickItem const& control = Scene::controlOf(*box);
    QQuickItem const* const indicator = firstNamed(control, QStringLiteral("boxIndicator"));
    REQUIRE(indicator != nullptr);
    qreal const unit = themeNumber(scene, "unitHeight");
    qreal const line = control.property("implicitContentHeight").toReal();
    CHECK(control.height() == Catch::Approx(std::max(line, unit)).margin(0.5));
    CHECK(indicator->height() == Catch::Approx(unit).margin(0.5));

    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme->setProperty("touchTargets", true));
    scene.settle();
    qreal const half = themeNumber(scene, "touchHeight") / 2;
    CHECK(indicator->height() == Catch::Approx(half).margin(0.5));
    CHECK(indicator->width() == Catch::Approx(half).margin(0.5));
    CHECK(control.height() >= themeNumber(scene, "targetHeight") - 0.5);
}

// Mutation: leave the connector filling its cell (it touches the label before it and the circle after it).
TEST_CASE("qt_quick widgets: a step connector stands a step of 2 off the steps either side", "[qt_quick]") {
    Scene scene;
    scene.window().resize(600, 200);
    auto steps = scene.backend().createSteps(nullptr);
    steps->setSteps({{.label = "Product", .state = ui::StepState::Done},
                     {.label = "Conditions", .state = ui::StepState::Active},
                     {.label = "Tests", .state = ui::StepState::Pending}});
    steps->setCurrent(1);
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    qreal gap = 0;
    REQUIRE(QMetaObject::invokeMethod(theme, "spaceOf", Q_RETURN_ARG(qreal, gap), Q_ARG(int, 2)));
    QQuickItem& indicator = Scene::itemOf(*steps);
    auto const labels = namedItems(indicator, "label");
    auto const circles = namedItems(indicator, "circle");
    auto const connectors = namedItems(indicator, "connector");
    REQUIRE(labels.size() == 3);
    REQUIRE(circles.size() == 3);
    REQUIRE(connectors.size() == 2);
    for (qsizetype i = 0; i < connectors.size(); ++i) {
        QQuickItem const& connector = *connectors.at(i);
        qreal const left = connector.mapToScene(QPointF{0, 0}).x();
        qreal const right = connector.mapToScene(QPointF{connector.width(), 0}).x();
        QQuickItem const& before = *labels.at(i);
        qreal const labelRight = before.mapToScene(QPointF{before.width(), 0}).x();
        qreal const circleLeft = circles.at(i + 1)->mapToScene(QPointF{0, 0}).x();
        INFO("connector " << i);
        CHECK(left >= labelRight + gap - 0.5);
        CHECK(right <= circleLeft - gap + 0.5);
        CHECK(connector.width() > 0);
    }
}

// Mutation: put the content item back (a square button with `nav.back` and no set draws nothing, one with an unnamed
// `scan` icon and no label stays blank, and `close` draws no glyph).
TEST_CASE("qt_quick widgets: an icon-only button is never blank when the theme does not name its icon", "[qt_quick]") {
    Scene scene;
    auto pager = scene.backend().createButton(nullptr);
    pager->setIcon("nav.back");
    pager->setShape(ui::ControlShape::Square);
    pager->setAccessibleName("Previous page");
    auto scan = scene.backend().createButton(nullptr);
    scan->setIcon("scan");
    scan->setAccessibleName("Scan");
    auto close = scene.backend().createButton(nullptr);
    close->setIcon("close");
    close->setAccessibleName("Close");
    scene.settle();

    QQuickItem const* const chevron = firstNamed(Scene::itemOf(*pager), QStringLiteral("navChevron"));
    REQUIRE(chevron != nullptr);
    CHECK(chevron->isVisible());
    CHECK(chevron->height() >= 0.55 * themeNumber(scene, "bodyPixels"));
    QQuickItem const* const scanText = firstNamed(Scene::itemOf(*scan), QStringLiteral("contentLabel"));
    REQUIRE(scanText != nullptr);
    CHECK(scanText->isVisible());
    CHECK(scanText->property("text").toString() == QStringLiteral("Scan"));
    QQuickItem const* const closeText = firstNamed(Scene::itemOf(*close), QStringLiteral("contentLabel"));
    REQUIRE(closeText != nullptr);
    CHECK(closeText->property("text").toString() == QStringLiteral("×"));
}

// Mutation: ignore the style (no anchor in the label and no proxy), fire the action on a click of the proxy only, or
// leave the stretched action in the message's row.
TEST_CASE("qt_quick widgets: a link banner draws its action as an anchor in the sentence, behind an accessible proxy",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(600, 300);
    auto banner = scene.backend().createBanner(nullptr);
    banner->setLayout({.width = ui::Sizing::stretch()});
    banner->setTone(ui::Tone::Warn);
    banner->setSpans(
        {{.text = "1 field needs attention: "}, {.text = "Containers per pull", .action = true}, {.text = "."}});
    banner->setActionLabel("Containers per pull");
    banner->setActionStyle(ui::BannerActionStyle::Link, false);
    int fired = 0;
    banner->setOnAction([&fired] { ++fired; });
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*banner);
    auto* const message = item.findChild<QQuickItem*>(QStringLiteral("message"));
    REQUIRE(message != nullptr);
    QString const markup = message->property("text").toString();
    CHECK(markup.count(QStringLiteral("<a href=\"action\"")) == 1);
    CHECK((markup.contains(QStringLiteral("Containers per pull</span></a>")) ||
           markup.contains(QStringLiteral("Containers per pull</a>"))));
    CHECK(markup.indexOf(QStringLiteral("</a>")) < markup.lastIndexOf(QStringLiteral(".")));
    CHECK(item.findChild<QQuickItem*>(QStringLiteral("action"))->isVisible() == false);

    QMetaObject::invokeMethod(message, "linkActivated", Q_ARG(QString, QStringLiteral("action")));
    CHECK(fired == 1);

    auto* const proxy = item.findChild<QQuickItem*>(QStringLiteral("actionProxy"));
    REQUIRE(proxy != nullptr);
    QAccessibleInterface const* const node = QAccessible::queryAccessibleInterface(proxy);
    REQUIRE(node != nullptr);
    CHECK(node->role() == QAccessible::Button);
    CHECK(node->text(QAccessible::Name) == QStringLiteral("Containers per pull"));
    proxy->forceActiveFocus();
    scene.key(Qt::Key_Return);
    CHECK(fired == 2);
}

// Mutation: a link banner whose runs name no action gets no anchor after them.
TEST_CASE("qt_quick widgets: a link banner without an action run puts the link after the message", "[qt_quick]") {
    Scene scene;
    auto banner = scene.backend().createBanner(nullptr);
    banner->setText("Offline");
    banner->setActionLabel("Retry");
    banner->setActionStyle(ui::BannerActionStyle::Link, false);
    scene.settle();
    auto* const message = Scene::itemOf(*banner).findChild<QQuickItem*>(QStringLiteral("message"));
    REQUIRE(message != nullptr);
    QString const markup = message->property("text").toString();
    CHECK(markup.contains(QStringLiteral("Offline")));
    CHECK(markup.indexOf(QStringLiteral("Offline")) < markup.indexOf(QStringLiteral("<a href=\"action\"")));
    CHECK(markup.contains(QStringLiteral("Retry")));
}

// Mutation: ignore `stretch` (the action stays at the trailing edge of the message's row).
TEST_CASE("qt_quick widgets: a stretched button action is as wide as the banner's content and below the text",
          "[qt_quick]") {
    Scene scene;
    scene.window().resize(600, 300);
    auto banner = scene.backend().createBanner(nullptr);
    banner->setLayout({.width = ui::Sizing::stretch()});
    banner->setText("Run 4 is overdue");
    banner->setActionLabel("Open run");
    banner->setActionStyle(ui::BannerActionStyle::Button, true);
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*banner);
    auto* const message = item.findChild<QQuickItem*>(QStringLiteral("message"));
    auto* const action = item.findChild<QQuickItem*>(QStringLiteral("action"));
    REQUIRE((message != nullptr && action != nullptr));
    QPointF const messageAt = message->mapToItem(&item, QPointF{0, 0});
    QPointF const actionAt = action->mapToItem(&item, QPointF{0, 0});
    CHECK(actionAt.y() >= messageAt.y() + message->height());
    CHECK(action->width() == Catch::Approx(item.width() - (2 * actionAt.x())).margin(1.0));
    auto const* const background = action->property("background").value<QObject*>();
    REQUIRE(background != nullptr);
    CHECK_FALSE(background->property("ghost").toBool());
}

namespace {

/// The x of the first character's rectangle in a single-line text control: 0 while its text starts at the left edge of
/// the text area, negative once the field has scrolled.
qreal firstCharacterX(QQuickItem& control) {
    QRectF rectangle;
    REQUIRE(
        QMetaObject::invokeMethod(&control, "positionToRectangle", Q_RETURN_ARG(QRectF, rectangle), Q_ARG(int, 0)));
    return rectangle.x();
}

}  // namespace

// Mutation: leave the field's `autoScroll` at its default (the first check reads the end of the text, as stock Qt
// does).
TEST_CASE("qt_quick widgets: a text input narrower than its text shows the start until it has the focus",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setLayout({.width = ui::Sizing::fixed(10), .height = ui::Sizing::content()});
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    input->setLayout({.width = ui::Sizing::fixed(10), .height = ui::Sizing::content()});
    input->setText("Ease, finished product of a lot of letters");
    scene.settle();
    QQuickItem& control = Scene::controlOf(*input);
    REQUIRE(control.width() < 100.0);
    qreal const padding = 0.0;
    CHECK(firstCharacterX(control) == Catch::Approx(padding));

    control.forceActiveFocus();
    scene.settle();
    scene.key(Qt::Key_End);
    CHECK(firstCharacterX(control) < 0.0);

    control.setFocus(false);
    scene.settle();
    CHECK_FALSE(control.hasActiveFocus());
    CHECK(firstCharacterX(control) == Catch::Approx(padding));
}

// Mutation: as above, in the date-time input's field.
TEST_CASE("qt_quick widgets: a date-time input narrower than its text shows the start until it has the focus",
          "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setLayout({.width = ui::Sizing::fixed(10), .height = ui::Sizing::content()});
    auto input = scene.backend().createDateTimeInput(column.get(), ui::DateMode::DateTime, 0);
    input->setLayout({.width = ui::Sizing::fixed(10), .height = ui::Sizing::content()});
    input->setValue(
        morph::time::Timestamp{DateTime{year{2026}, month{10}, day{4}, hours{9}, minutes{41}, seconds{0}}});
    scene.settle();
    QQuickItem& control = Scene::controlOf(*input);
    REQUIRE(control.width() < 100.0);
    qreal const padding = 0.0;
    CHECK(firstCharacterX(control) == Catch::Approx(padding));

    control.forceActiveFocus();
    scene.settle();
    scene.key(Qt::Key_End);
    CHECK(firstCharacterX(control) < 0.0);

    control.setFocus(false);
    scene.settle();
    CHECK(firstCharacterX(control) == Catch::Approx(padding));
}

namespace {

/// The inset of a text control's text from its leading edge.
qreal textInset(QQuickItem const& control) { return control.property("leftPadding").toReal(); }

/// Where the first line starts below the top of a text control. A single-line field reports its rectangle inside
/// the padding, a text area's includes it.
qreal textTop(QQuickItem& control, bool multiline) {
    QRectF rectangle;
    REQUIRE(
        QMetaObject::invokeMethod(&control, "positionToRectangle", Q_RETURN_ARG(QRectF, rectangle), Q_ARG(int, 0)));
    return (multiline ? 0.0 : control.property("topPadding").toReal()) + rectangle.y();
}

}  // namespace

// Mutation: leave one control on its own step (the text input's 12, the text area's 16, the date input's 12 or the
// select's 8), or leave the token unread.
TEST_CASE("qt_quick widgets: every input's text starts input.paddingX from its edge", "[qt_quick]") {
    Scene scene;
    auto const tokens =
        ui::parseTokens(R"({"input": {"paddingX": {"$type": "dimension", "$value": {"value": 10, "unit": "px"}}}})");
    REQUIRE(tokens);
    auto const resolved = ui::resolveTokens({&*tokens});
    REQUIRE(resolved);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(*resolved)).empty());
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    auto area = scene.backend().createTextInput(column.get(), ui::TextInputMode::Multiline);
    auto date = scene.backend().createDateTimeInput(column.get(), ui::DateMode::Date, 0);
    auto select = scene.backend().createSelect(column.get(), ui::SelectStyle::Dropdown);
    input->setText("Signer");
    area->setText("Reason");
    select->setOptions({{.key = std::string{"a"}, .label = "Alpha"}});
    select->setSelected(ui::Key{std::string{"a"}});
    scene.settle();
    CHECK(textInset(Scene::controlOf(*input)) == Catch::Approx(10.0));
    CHECK(textInset(Scene::controlOf(*area)) == Catch::Approx(10.0));
    QQuickItem const& dateControl = Scene::controlOf(*date);
    CHECK(dateControl.property("leftPadding").toReal() == Catch::Approx(10.0));
    CHECK(dateControl.property("rightPadding").toReal() >= 10.0);
    QQuickItem const* const value = findNamed(Scene::itemOf(*select), QStringLiteral("value"));
    REQUIRE(value != nullptr);
    CHECK(value->property("leftPadding").toReal() == Catch::Approx(10.0));
}

// Mutation: leave the text area's vertical padding at its own step (its first line sits lower than a single-line
// input's text).
TEST_CASE("qt_quick widgets: a text area's first line sits where a single-line input's text sits", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    auto area = scene.backend().createTextInput(column.get(), ui::TextInputMode::Multiline);
    input->setText("Signer");
    area->setText("Reason");
    scene.settle();
    QQuickItem& inputControl = Scene::controlOf(*input);
    QQuickItem& areaControl = Scene::controlOf(*area);
    CHECK(textTop(areaControl, true) == Catch::Approx(textTop(inputControl, false)).margin(1.0));
    // And with the stock inset, the area's text is as far in as the input's.
    CHECK(textInset(areaControl) == Catch::Approx(textInset(inputControl)));
}

namespace {

/// A selected item button whose content is a stretching title and a badge, under @p surface.
struct SelectedEntry {
    std::unique_ptr<ui::ButtonWidget> button;
    std::unique_ptr<ui::StackWidget> row;
    std::unique_ptr<ui::TextWidget> title;
    std::unique_ptr<ui::BadgeWidget> badge;
};

SelectedEntry makeSelectedEntry(Scene& scene, ui::ContainerWidget* parent, std::string_view surface) {
    SelectedEntry entry;
    entry.button = scene.backend().createButton(parent);
    entry.button->setStyle(ui::ButtonStyle::Item);
    entry.button->setLabel("Instrument 3");
    entry.button->setLayout({.width = ui::Sizing::stretch(), .height = ui::Sizing::content()});
    if (!surface.empty()) {
        entry.button->setSurface(surface);
    }
    entry.row = scene.backend().createStack(&entry.button->content(), ui::Axis::Horizontal);
    entry.row->setLayout({.width = ui::Sizing::stretch(), .height = ui::Sizing::content()});
    entry.title = scene.backend().createText(entry.row.get());
    entry.title->setText("Instrument 3");
    entry.title->setLayout({.width = ui::Sizing::stretch(), .height = ui::Sizing::content()});
    entry.badge = scene.backend().createBadge(entry.row.get());
    entry.badge->setText("12");
    entry.button->setSelected(true);
    return entry;
}

/// The colour the title text is drawn in: the first visible Text of @p root showing @p text.
QColor drawnColor(QQuickItem& root, QString const& text) {
    for (QQuickItem const* const candidate : Scene::itemsOf(root, "QQuickText")) {
        if (candidate->isVisible() && candidate->property("text").toString() == text) {
            return candidate->property("color").value<QColor>();
        }
    }
    FAIL("no visible text " << text.toStdString());
    return {};
}

/// The `Button` inside a MorphButton.
QQuickItem& buttonControl(ui::Widget const& widget) {
    auto* const control = qobject_cast<QQuickItem*>(base(widget).part("focusTarget"));
    REQUIRE(control != nullptr);
    return *control;
}

/// The 3 px accent bar of an item's background, or nothing.
QQuickItem* accentBar(QQuickItem& control) {
    auto* const background = control.property("background").value<QQuickItem*>();
    REQUIRE(background != nullptr);
    for (QQuickItem* const child : background->childItems()) {
        if (child->width() == 3.0 && child->objectName().isEmpty()) {
            return child;
        }
    }
    return nullptr;
}

}  // namespace

// Mutation: draw the selected item's text in the accent (the content's text is the accent while selected), or draw
// the background under the button's label only (the badge lies outside it).
TEST_CASE("qt_quick widgets: a selected item with content is marked across it, and keeps its text colour under accent",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setLayout({.width = ui::Sizing::fixed(300), .height = ui::Sizing::content()});
    auto entry = makeSelectedEntry(scene, column.get(), "");
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    auto* const scheme = theme->property("themeScheme").value<QObject*>();
    REQUIRE(scheme != nullptr);
    QQuickItem& control = buttonControl(*entry.button);
    auto* const background = control.property("background").value<QQuickItem*>();
    REQUIRE(background != nullptr);
    CHECK(background->width() == Catch::Approx(control.width()));
    QQuickItem const& badge = Scene::itemOf(*entry.badge);
    CHECK(badge.mapToScene(QPointF{badge.width(), 0}).x() <=
          background->mapToScene(QPointF{background->width(), 0}).x() + 0.5);
    QQuickItem const* const bar = accentBar(control);
    REQUIRE(bar != nullptr);
    CHECK(bar->isVisible());
    auto const accent = scheme->property("accent").value<QColor>();
    auto const text = scheme->property("text").value<QColor>();
    REQUIRE(accent != text);
    QQuickItem& root = Scene::itemOf(*entry.button);
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == text);
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) != accent);
    // Deselected, the text returns to the scheme's text with nothing adopted again.
    entry.button->setSelected(false);
    scene.settle();
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == text);
    entry.button->setSelected(true);
    scene.settle();
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == text);
}

// Mutation: ignore `listSelectionFill` in the content's scheme (the label stays the accent) or in the background (the
// bar shows).
TEST_CASE("qt_quick widgets: on a surface whose list selection is fill, a selected item has no bar and a text label",
          "[qt_quick]") {
    Scene scene;
    auto const fillTokens = ui::parseTokens(R"({"list": {"selection": {"$type": "keyword", "$value": "fill"}}})");
    REQUIRE(fillTokens);
    auto const fillResolved = ui::resolveTokens({&*fillTokens});
    REQUIRE(fillResolved);
    std::map<std::string, ui::ThemeValues, std::less<>> const surfaces{{"sidebar", ui::themeValues(*fillResolved)}};
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(), surfaces).empty());
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setLayout({.width = ui::Sizing::fixed(300), .height = ui::Sizing::content()});
    auto entry = makeSelectedEntry(scene, column.get(), "sidebar");
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    auto* const sidebar = theme->property("sidebarScheme").value<QObject*>();
    REQUIRE(sidebar != nullptr);
    QQuickItem& control = buttonControl(*entry.button);
    QQuickItem const* const bar = accentBar(control);
    REQUIRE(bar != nullptr);
    CHECK_FALSE(bar->isVisible());
    QQuickItem& root = Scene::itemOf(*entry.button);
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == sidebar->property("text").value<QColor>());
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) != sidebar->property("accent").value<QColor>());
}

// Mutation: measure the text with `metrics.advanceWidth` alone, so the width does not follow a font that changes
// after the text is set (the Section text keeps its regular-weight width and wraps).
TEST_CASE("qt_quick widgets: a text whose role is set after its text is as wide as its own font needs", "[qt_quick]") {
    for (auto const role : {ui::TextRole::Section, ui::TextRole::Heading}) {
        Scene scene;
        auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
        auto const text = scene.backend().createText(row.get());
        text->setText("System suitability");
        text->setRole(role);
        scene.settle();
        QQuickItem const& label = Scene::controlOf(*text);
        INFO("role " << static_cast<int>(role) << ", width " << Scene::itemOf(*text).width());
        CHECK(label.property("lineCount").toInt() == 1);
        CHECK(Scene::itemOf(*text).implicitWidth() >= label.property("contentWidth").toDouble());
    }
}

TEST_CASE("qt_quick widgets: a text follows a body size the theme changes after it is mounted", "[qt_quick]") {
    Scene scene;
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto const text = scene.backend().createText(row.get());
    text->setText("System suitability");
    scene.settle();
    double const before = Scene::itemOf(*text).implicitWidth();
    auto const tokens = ui::parseTokens(
        R"({"font": {"size": {"$type": "dimension", "body": {"$value": {"value": 22, "unit": "px"}}}}})");
    REQUIRE(tokens);
    auto const resolved = ui::resolveTokens({&*tokens});
    REQUIRE(resolved);
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(*resolved)).empty());
    scene.settle();
    CHECK(Scene::itemOf(*text).implicitWidth() > before + 10);
    CHECK(Scene::controlOf(*text).property("lineCount").toInt() == 1);
}

// Mutation: leave `fitted` to the text and the width alone (a one-line text whose role is set after its text keeps the
// cut it was first given, and draws past its width in its larger font).
TEST_CASE("qt_quick widgets: a one-line text whose role is set after its text elides by its own font", "[qt_quick]") {
    Scene scene;
    // The width is taken from the font in use: the fewest layout units that hold the label in the body font, which
    // must still be narrower than the heading font needs.
    double bodyWidth = 0;
    double headingWidth = 0;
    double unitWidth = 0;
    {
        Scene probe;
        auto const probeRow = probe.backend().createStack(nullptr, ui::Axis::Horizontal);
        auto const body = probe.backend().createText(probeRow.get());
        body->setText("System suitability");
        auto const heading = probe.backend().createText(probeRow.get());
        heading->setText("System suitability");
        heading->setRole(ui::TextRole::Heading);
        probe.settle();
        bodyWidth = Scene::itemOf(*body).implicitWidth();
        headingWidth = Scene::itemOf(*heading).implicitWidth();
        auto const ruler = probe.backend().createText(probeRow.get());
        ruler->setLayout({.width = ui::Sizing::fixed(10)});
        probe.settle();
        unitWidth = Scene::itemOf(*ruler).width() / 10;
    }
    REQUIRE(unitWidth > 0);
    int const units = static_cast<int>(std::ceil((bodyWidth + 1) / unitWidth));
    INFO("body " << bodyWidth << ", heading " << headingWidth << ", " << units << " units of " << unitWidth);
    REQUIRE((units * unitWidth) + 2 < headingWidth);
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto const text = scene.backend().createText(row.get());
    text->setLayout({.width = ui::Sizing::fixed(units)});
    text->setText("System suitability");
    QQuickItem& item = Scene::itemOf(*text);
    item.setProperty("singleLine", true);
    scene.settle();
    REQUIRE_FALSE(item.property("elided").toBool());
    text->setRole(ui::TextRole::Heading);
    scene.settle();
    INFO("width " << item.width() << ", fitted " << item.property("fitted").toString().toStdString());
    CHECK(item.property("elided").toBool());
    CHECK(item.property("fitted").toString().endsWith(QStringLiteral("\u2026")));
    CHECK(Scene::controlOf(*text).property("lineCount").toInt() == 1);
}

// Mutation: gate the measure on `pixelSize > 0` (the platform's strong font has a point size, so this is 0).
TEST_CASE("qt_quick widgets: a Section text measures a width when the theme names no font family", "[qt_quick]") {
    Scene scene;
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto const text = scene.backend().createText(row.get());
    text->setText("System suitability");
    text->setRole(ui::TextRole::Section);
    scene.settle();
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    CHECK(theme->property("fontFamilies").toStringList().isEmpty());
    CHECK(Scene::itemOf(*text).implicitWidth() > 50);
}

// Mutation: leave the check box's side padding and spacing to the Basic style (the box sits 6 px in, and its label
// follows it by 6).
TEST_CASE("qt_quick widgets: a check box sits at its column's edge and its label a step after it", "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const heading = scene.backend().createText(column.get());
    heading->setText("Condition on receipt");
    auto const box = scene.backend().createCheckbox(column.get());
    box->setLabel("Intact");
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*box);
    auto const* const indicator = item.findChild<QQuickItem*>(QStringLiteral("boxIndicator"));
    REQUIRE(indicator != nullptr);
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    double const step = theme->property("space").value<QList<qreal>>().at(2);
    QQuickItem const& headingItem = Scene::itemOf(*heading);
    CHECK(indicator->mapToItem(&headingItem, QPointF{0, 0}).x() == Catch::Approx(0.0).margin(0.5));
    QQuickItem const& labelItem = Scene::controlOf(*box);
    auto const* const content = labelItem.property("contentItem").value<QQuickItem*>();
    REQUIRE(content != nullptr);
    CHECK(content->property("leftPadding").toDouble() == Catch::Approx(indicator->width() + step).margin(0.5));
    CHECK(labelItem.property("leftPadding").toDouble() == Catch::Approx(0.0));
    CHECK(labelItem.property("spacing").toDouble() == Catch::Approx(step));
}

// Mutation: report the whole line as the minimum (a plain text of 300 px asks for 300), or count only the body face
// (a run in the strong face is measured too narrow).
TEST_CASE("qt_quick widgets: a text that wraps asks for no more than its widest word", "[qt_quick]") {
    Scene scene;
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    auto const text = scene.backend().createText(row.get());
    text->setText("ELISA, host cell protein");
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*text);
    auto const widthOf = [&text](QString const& word) {
        return QFontMetricsF{Scene::controlOf(*text).property("font").value<QFont>()}.horizontalAdvance(word);
    };
    double const slack = item.property("wrapSlack").toDouble();
    double widest = 0;
    for (QString const& word :
         {QStringLiteral("ELISA,"), QStringLiteral("host"), QStringLiteral("cell"), QStringLiteral("protein")}) {
        widest = std::max(widest, widthOf(word));
    }
    CHECK(item.property("wrapMinimumWidth").toDouble() == Catch::Approx(widest + slack));
    CHECK(item.property("wrapMinimumWidth").toDouble() < item.implicitWidth() / 2);

    // Set after the text, a role of another face moves it.
    double const regular = item.property("wrapMinimumWidth").toDouble();
    text->setRole(ui::TextRole::Heading);
    scene.settle();
    CHECK(item.property("wrapMinimumWidth").toDouble() > regular);

    // A mono text is one line: its minimum is its width.
    text->setRole(ui::TextRole::Mono);
    scene.settle();
    CHECK(item.property("wrapMinimumWidth").toDouble() == Catch::Approx(item.implicitWidth()));
}

// Mutation: read `label.implicitWidth` as it is for runs (a fraction of a pixel): a layout that snaps the width down
// to a whole pixel then lays the rich text out narrower than its ideal width and wraps its last words.
TEST_CASE("qt_quick widgets: a text of runs asks for a whole number of pixels and stays on one line in a content row",
          "[qt_quick]") {
    Scene scene;
    auto const row = scene.backend().createStack(nullptr, ui::Axis::Horizontal);
    row->setLayout({.width = ui::Sizing::fixed(1000), .height = ui::Sizing::content()});
    auto const text = scene.backend().createText(row.get());
    text->setSpans({{.text = "ELISA, host cell protein \xC2\xB7 worksheet "}, {.text = "WS-2026-0415", .mono = true}});
    scene.settle();
    QQuickItem const& item = Scene::itemOf(*text);
    double const asked = item.implicitWidth();
    CHECK(asked == std::floor(asked));
    QQuickItem const& label = Scene::controlOf(*text);
    CHECK(label.width() >= asked);
    CHECK(label.property("contentHeight").toDouble() <
          1.5 * QFontMetricsF{label.property("font").value<QFont>()}.height());
}

namespace {

/// Applies a `sidebar` surface that sets `color.selectionText` to @p selectionText under the `list.selection` look
/// @p look, and returns the sidebar scheme.
QObject& applySidebarSelectionText(Scene& scene, std::string_view look, std::string_view selectionText) {
    auto const tokens =
        ui::parseTokens(std::format(R"({{"list": {{"selection": {{"$type": "keyword", "$value": "{}"}}}},)"
                                    R"( "color": {{"selectionText": {{"$type": "color", "$value": "{}"}}}}}})",
                                    look, selectionText));
    REQUIRE(tokens);
    auto const resolved = ui::resolveTokens({&*tokens});
    REQUIRE(resolved);
    std::map<std::string, ui::ThemeValues, std::less<>> const surfaces{{"sidebar", ui::themeValues(*resolved)}};
    REQUIRE(morph::qt_quick::applyTheme(scene.engine(), ui::themeValues(), surfaces).empty());
    auto* const theme = scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    REQUIRE(theme != nullptr);
    auto* const sidebar = theme->property("sidebarScheme").value<QObject*>();
    REQUIRE(sidebar != nullptr);
    return *sidebar;
}

}  // namespace

// Mutation: read the scheme's `text` for the selected content (the colour stays the surface's text), or ignore
// `listSelectionFill` for the selection text (a bar-less item keeps `text`).
TEST_CASE("qt_quick widgets: a selected item's content draws in the surface's selection text, under fill",
          "[qt_quick]") {
    Scene scene;
    QObject const& sidebar = applySidebarSelectionText(scene, "fill", "#fefefe");
    REQUIRE(sidebar.property("hasSelectionText").toBool());
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setLayout({.width = ui::Sizing::fixed(300), .height = ui::Sizing::content()});
    auto entry = makeSelectedEntry(scene, column.get(), "sidebar");
    scene.settle();
    QQuickItem& control = buttonControl(*entry.button);
    QQuickItem const* const bar = accentBar(control);
    REQUIRE(bar != nullptr);
    CHECK_FALSE(bar->isVisible());
    QQuickItem& root = Scene::itemOf(*entry.button);
    auto const selectionText = QColor{QStringLiteral("#fefefe")};
    auto const text = sidebar.property("text").value<QColor>();
    REQUIRE(selectionText != text);
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == selectionText);
    entry.button->setSelected(false);
    scene.settle();
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == text);
    entry.button->setSelected(true);
    scene.settle();
    CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == selectionText);
}

// Mutation: leave the label on the scheme's `text` while selected (only the content follows), or keep the accent for
// the label under accent.
TEST_CASE("qt_quick widgets: a selected item's own label draws in the selection text, under accent and fill",
          "[qt_quick]") {
    for (std::string_view const look : {"accent", "fill"}) {
        Scene scene;
        QObject const& sidebar = applySidebarSelectionText(scene, look, "#fefefe");
        auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
        column->setLayout({.width = ui::Sizing::fixed(300), .height = ui::Sizing::content()});
        auto button = scene.backend().createButton(column.get());
        button->setStyle(ui::ButtonStyle::Item);
        button->setLabel("Instrument 3");
        button->setSurface("sidebar");
        button->setSelected(true);
        scene.settle();
        QQuickItem& root = Scene::itemOf(*button);
        INFO(look);
        CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == QColor{QStringLiteral("#fefefe")});
        CHECK(drawnColor(root, QStringLiteral("Instrument 3")) != sidebar.property("accent").value<QColor>());
        button->setSelected(false);
        scene.settle();
        CHECK(drawnColor(root, QStringLiteral("Instrument 3")) == sidebar.property("text").value<QColor>());
    }
}

namespace {

/// What Qt's own word-wrapping makes of @p text laid out in @p font: the widest line when the label is one pixel
/// wide, which is the widest piece Qt's line breaker keeps whole. @p format is `Text.PlainText` or `Text.RichText`.
qreal qtWidestSegment(Scene& scene, QString const& text, QFont const& font, QString const& format) {
    QQmlComponent component{&scene.engine()};
    component.setData(
        ("import QtQuick\nText { wrapMode: Text.WordWrap; width: 1; textFormat: Text." + format + " }").toUtf8(),
        QUrl{});
    std::unique_ptr<QObject> made{component.create()};
    REQUIRE(made != nullptr);
    auto* const label = qobject_cast<QQuickItem*>(made.get());
    REQUIRE(label != nullptr);
    label->setParentItem(scene.window().contentItem());
    label->setProperty("font", font);
    label->setProperty("text", text);
    scene.settle();
    qreal const width = label->property("contentWidth").toReal();
    label->setParentItem(nullptr);
    return width;
}

/// What `Theme.textMeasure` says is the widest segment of @p pieces, each a `{text, font}` map.
qreal measuredSegment(QObject& theme, QVariantList const& pieces) {
    auto* const measure = theme.property("textMeasure").value<QObject*>();
    REQUIRE(measure != nullptr);
    qreal widest = -1;
    REQUIRE(
        QMetaObject::invokeMethod(measure, "widestSegment", Q_RETURN_ARG(qreal, widest), Q_ARG(QVariantList, pieces)));
    return widest;
}

QVariantMap pieceOf(QString const& text, QFont const& font) {
    QVariantMap piece;
    piece.insert(QStringLiteral("text"), text);
    piece.insert(QStringLiteral("font"), font);
    return piece;
}

}  // namespace

// Mutation: leave the `Theme.textMeasure` write out of Context's constructor (the theme keeps none, and a wrapping
// text keeps no minimum).
TEST_CASE("qt_quick widgets: the backend gives the theme its text measure", "[qt_quick]") {
    Scene scene;
    CHECK(themeOf(scene)->property("textMeasure").value<QObject*>() != nullptr);
}

// Mutation: split the text at `/\s+/` again in `wrapMinimumWidth`, or measure the segments of a plain text without
// `QTextBoundaryFinder` (a no-break space, a zero-width space, a slash and a no-break hyphen then break differently
// from Qt's own wrap).
TEST_CASE("qt_quick widgets: a text's widest segment is the widest piece Qt's own wrapping keeps whole",
          "[qt_quick]") {
    Scene scene;
    QObject* const theme = themeOf(scene);
    auto const font = theme->property("bodyFont").value<QFont>();
    for (QString const& text :
         {QStringLiteral("Assay \u00b7 95.0\u2013105.0"), QStringLiteral("Assay \u00b7 95.0\u2013\u200b105.0"),
          QStringLiteral("Paracetamol\u00a0500\u00a0mg and a lot"), QStringLiteral("usr/local/share/data/files"),
          QStringLiteral("SOP\u2011CHR\u2011012. is current"), QStringLiteral("a plain sentence of ordinary words")}) {
        INFO(text.toStdString());
        qreal const measured = measuredSegment(*theme, {pieceOf(text, font)});
        qreal const wrapped = qtWidestSegment(scene, text, font, QStringLiteral("PlainText"));
        CHECK(measured == Catch::Approx(wrapped).margin(1.0));
    }
    // The old split on whitespace gave 72.4 against Qt's 119.4 for a text joined by no-break spaces: the control for
    // the case above is a measure that cannot tell them apart.
    QString const joined = QStringLiteral("Paracetamol\u00a0500\u00a0mg");
    CHECK(qtWidestSegment(scene, joined, font, QStringLiteral("PlainText")) >
          measuredSegment(*theme, {pieceOf(QStringLiteral("Paracetamol"), font)}));
}

// Mutation: measure every piece of a run text in the first piece's face (a strong half of a word is the body width).
TEST_CASE("qt_quick widgets: a word split between two runs is one segment, each part in its own face", "[qt_quick]") {
    Scene scene;
    QObject* const theme = themeOf(scene);
    auto const font = theme->property("bodyFont").value<QFont>();
    QFont bold = font;
    bold.setWeight(QFont::Bold);
    qreal const measured =
        measuredSegment(*theme, {pieceOf(QStringLiteral("Para"), font), pieceOf(QStringLiteral("cetamol 500"), bold)});
    qreal const wrapped =
        qtWidestSegment(scene, QStringLiteral("Para<b>cetamol</b> 500"), font, QStringLiteral("RichText"));
    CHECK(measured == Catch::Approx(wrapped).margin(1.5));
    // The word is wider than it would be all in the body face, where the installed fonts have a bold face wider than
    // the regular one.
    if (QFontMetricsF{bold}.horizontalAdvance(QStringLiteral("cetamol")) >
        QFontMetricsF{font}.horizontalAdvance(QStringLiteral("cetamol"))) {
        CHECK(measured > measuredSegment(*theme, {pieceOf(QStringLiteral("Paracetamol 500"), font)}));
    }
}

// Mutation: leave `contentMinimumWidth` out of MorphText (the text keeps -1), or give a one-line text a minimum.
TEST_CASE(
    "qt_quick widgets: a text that wraps is never narrower than its widest segment, and a one-line text has no "
    "minimum",
    "[qt_quick]") {
    Scene scene;
    scene.window().resize(500, 300);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const wrapping = scene.backend().createText(column.get());
    wrapping->setText("Paracetamol\u00a0500\u00a0mg and a few words");
    auto const oneLine = scene.backend().createText(column.get());
    oneLine->setText("Paracetamol\u00a0500\u00a0mg and a few words");
    Scene::itemOf(*oneLine).setProperty("singleLine", true);
    scene.settle();
    QObject* const theme = themeOf(scene);
    auto const font = theme->property("bodyFont").value<QFont>();
    qreal const segment =
        measuredSegment(*theme, {pieceOf(QStringLiteral("Paracetamol\u00a0500\u00a0mg and a few words"), font)});
    QQuickItem const& item = Scene::itemOf(*wrapping);
    CHECK(item.property("contentMinimumWidth").toReal() >= segment);
    CHECK(item.property("contentMinimumWidth").toReal() <= segment + 2.5);
    CHECK(Scene::itemOf(*oneLine).property("contentMinimumWidth").toReal() < 0);
}

// Mutation: leave `contentMinimumWidth` unset on MorphKeyValue (the kind keeps -1), or the value's
// `Layout.minimumWidth` unset (a value narrows below its widest segment inside the pair).
TEST_CASE(
    "qt_quick widgets: a key-value is raised to its widest value segment, and an inline one by its caption column",
    "[qt_quick]") {
    Scene scene;
    scene.window().resize(700, 300);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    column->setAlign(ui::Align::Start);
    auto const stacked = scene.backend().createKeyValue(column.get());
    stacked->setCaptionPlacement(ui::CaptionPlacement::Above);
    stacked->setItems({{.label = "Lot", .value = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"}, {.label = "Owner", .value = "a b c"}});
    auto const inlined = scene.backend().createKeyValue(column.get());
    inlined->setItems({{.label = "Lot", .value = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"}, {.label = "Owner", .value = "a b c"}});
    scene.settle();
    QObject* const theme = themeOf(scene);
    auto const body = theme->property("bodyFont").value<QFont>();
    qreal const segment = measuredSegment(*theme, {pieceOf(QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ"), body)});
    qreal const unit = theme->property("unitWidth").toReal();
    qreal const caption = QFontMetricsF{body}.horizontalAdvance(QStringLiteral("Owner"));
    CHECK(Scene::itemOf(*stacked).property("contentMinimumWidth").toReal() >= segment - 0.5);
    CHECK(Scene::itemOf(*inlined).property("contentMinimumWidth").toReal() >= caption + (2 * unit) + segment - 0.5);
    // The value itself is held at its segment inside the grid, even where the kind's own minimum is not honoured.
    Scene::itemOf(*inlined).setProperty("honoursContentMinimum", false);
    inlined->setLayout({.width = ui::Sizing::fixed(8)});
    scene.settle();
    QQuickItem const* value = nullptr;
    for (QQuickItem const* const label : Scene::itemsOf(Scene::itemOf(*inlined), "QQuickText")) {
        if (label->property("text").toString() == QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ")) {
            value = label;
        }
    }
    REQUIRE(value != nullptr);
    CHECK(value->width() >= segment - 1.0);
}

// Mutation: leave `detail` out of StepsImpl::setSteps (no detail text), drop it from the accessible name, show it
// while unlabelled, or let the detail ask for its own width (the cell grows with it).
TEST_CASE("qt_quick widgets: a step's detail hangs under its label, shows only while labelled and never widens it",
          "[qt_quick]") {
    Scene scene;
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const plain = scene.backend().createSteps(column.get());
    plain->setSteps({{.label = "Received", .state = ui::StepState::Done}});
    auto const steps = scene.backend().createSteps(column.get());
    steps->setSteps({{.label = "Received",
                      .state = ui::StepState::Done,
                      .detail = "A. Weber, 12 November 2026 at 09:14 in the receiving bay"},
                     {.label = "Verified", .state = ui::StepState::Active}});
    steps->setCurrent(1);
    scene.settle();

    auto const stepCells = [](ui::StepsWidget const& widget) {
        QList<QQuickItem*> found;
        // The delegates are visual children of the layout, not QObject children of the widget.
        for (QQuickItem* const child : Scene::itemOf(widget).childItems()) {
            for (QQuickItem* const cell : child->childItems()) {
                if (cell->objectName() == QStringLiteral("step")) {
                    found.append(cell);
                }
            }
        }
        return found;
    };
    QList<QQuickItem*> const cells = stepCells(*steps);
    REQUIRE(cells.size() == 2);
    auto* const detail = cells.at(0)->findChild<QQuickItem*>(QStringLiteral("detail"));
    auto* const label = cells.at(0)->findChild<QQuickItem*>(QStringLiteral("label"));
    auto* const circle = cells.at(0)->findChild<QQuickItem*>(QStringLiteral("circle"));
    REQUIRE((detail != nullptr && label != nullptr && circle != nullptr));
    CHECK(detail->property("text").toString() ==
          QStringLiteral("A. Weber, 12 November 2026 at 09:14 in the receiving bay"));
    CHECK(detail->isVisible());
    CHECK(detail->y() >= label->y() + label->height());
    // The detail is cut at the label's width, so the step is no wider than one with no detail.
    CHECK(detail->width() <= label->width() + 0.5);
    CHECK(cells.at(0)->width() == stepCells(*plain).at(0)->width());
    // The circle is centred on the label's line.
    CHECK(circle->mapToItem(cells.at(0), QPointF{0, circle->height() / 2}).y() ==
          Catch::Approx(label->mapToItem(cells.at(0), QPointF{0, label->height() / 2}).y()).margin(1.0));
    auto* const bare = cells.at(1)->findChild<QQuickItem*>(QStringLiteral("detail"));
    REQUIRE(bare != nullptr);
    CHECK_FALSE(bare->isVisible());

    bool const wasActive = QAccessible::isActive();
    QAccessible::setActive(true);
    QAccessibleInterface const* const named = QAccessible::queryAccessibleInterface(cells.at(0));
    REQUIRE(named != nullptr);
    CHECK(named->text(QAccessible::Name) ==
          QStringLiteral("Received, A. Weber, 12 November 2026 at 09:14 in the receiving bay, done"));
    steps->setLabelled(false);
    scene.settle();
    CHECK_FALSE(detail->isVisible());
    CHECK(named->text(QAccessible::Name) ==
          QStringLiteral("Received, A. Weber, 12 November 2026 at 09:14 in the receiving bay, done"));
    QAccessible::setActive(wasActive);
}

// Mutation: size the room under a required field's control from its messages alone.
TEST_CASE("qt_quick widgets: a required field's error appears without moving what is below", "[qt_quick]") {
    Scene scene;
    scene.window().resize(400, 400);
    auto const column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto const input = scene.backend().createTextInput(column.get(), ui::TextInputMode::SingleLine);
    input->setCaption("Name", true);
    input->setRequired(true);
    input->setDescription("As on the label.");
    auto const below = scene.backend().createButton(column.get());
    below->setLabel("Below");
    scene.settle();
    QQuickItem& field = Scene::itemOf(*input);
    QQuickItem const& belowItem = Scene::itemOf(*below);
    qreal const fieldHeight = field.height();
    qreal const belowY = belowItem.y();

    input->setErrors({"Required"});
    scene.settle();
    CHECK(field.height() == Catch::Approx(fieldHeight));
    CHECK(belowItem.y() == Catch::Approx(belowY));
    QQuickItem const* const description = findNamed(field, QStringLiteral("description"));
    REQUIRE(description != nullptr);
    CHECK_FALSE(description->isVisible());

    input->setErrors({});
    scene.settle();
    CHECK(field.height() == Catch::Approx(fieldHeight));
    CHECK(belowItem.y() == Catch::Approx(belowY));
    CHECK(description->isVisible());
}

// Mutation: leave the picker button at its default height, past the field's border.
TEST_CASE("qt_quick widgets: a date input's picker button stays inside the field's border", "[qt_quick]") {
    Scene scene;
    auto input = scene.backend().createDateTimeInput(nullptr, ui::DateMode::Date, 0);
    scene.settle();
    QQuickItem& item = Scene::itemOf(*input);
    QQuickItem const* const button = findNamed(item, QStringLiteral("datePickerButton"));
    REQUIRE(button != nullptr);
    QQuickItem const* const parent = button->parentItem();
    INFO("button " << button->width() << "x" << button->height() << " in " << parent->width() << "x"
                   << parent->height());
    CHECK(button->height() <= parent->height() - 2 + 0.5);
    CHECK(button->width() == Catch::Approx(button->height()));
    CHECK(button->mapToItem(parent, QPointF{button->width(), 0}).x() <= parent->width() - 1 + 0.5);
}

// Mutation (QML): click the button on Return whatever the modifiers (the column's Ctrl+Enter never runs).
TEST_CASE("qt_quick widgets: Enter with a modifier on a focused button runs the ancestor's chord, not the button",
          "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    std::vector<std::string> chords;
    column->setKeys({"Ctrl+Enter"}, [&chords](std::string const& chord) { chords.push_back(chord); });
    auto button = scene.backend().createButton(column.get());
    button->setLabel("Cancel");
    int clicks = 0;
    button->setOnClick([&clicks] { ++clicks; });
    scene.settle();
    button->focus();
    scene.key(Qt::Key_Return, Qt::ControlModifier);
    scene.settle();
    CHECK(clicks == 0);
    CHECK(chords == std::vector<std::string>{"Ctrl+Enter"});
    scene.key(Qt::Key_Return);
    CHECK(clicks == 1);
}

// Mutation (QML): leave the banner's and the empty state's action buttons to Qt's Button (Space only: Enter does
// nothing).
TEST_CASE("qt_quick widgets: Enter presses the action of a banner and of an empty state", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto banner = scene.backend().createBanner(column.get());
    banner->setText("Could not load");
    banner->setActionLabel("Retry");
    banner->setActionStyle(ui::BannerActionStyle::Button, false);
    int retries = 0;
    banner->setOnAction([&retries] { ++retries; });
    auto empty = scene.backend().createEmptyState(column.get());
    empty->setTitle("Nothing");
    empty->setActionLabel("Create");
    int creates = 0;
    empty->setOnAction([&creates] { ++creates; });
    scene.settle();

    auto* const retry = Scene::itemOf(*banner).findChild<QQuickItem*>(QStringLiteral("action"));
    auto* const create = Scene::itemOf(*empty).findChild<QQuickItem*>(QStringLiteral("action"));
    REQUIRE(retry != nullptr);
    REQUIRE(create != nullptr);
    retry->forceActiveFocus();
    scene.key(Qt::Key_Return);
    CHECK(retries == 1);
    create->forceActiveFocus();
    scene.key(Qt::Key_Enter, Qt::KeypadModifier);
    CHECK(creates == 1);
}

// Mutation (QML): a second key handler on the tree beside the base's (the chord runs, then the tree selects too).
TEST_CASE("qt_quick widgets: a chord declared on a tree takes the key, which the tree does not handle again",
          "[qt_quick][tree]") {
    Scene scene;
    auto tree = scene.backend().createTree(nullptr);
    auto label = scene.backend().createText(tree.get());
    label->setText("one");
    tree->setRows({{.key = ui::Key{std::int64_t{1}}, .depth = 0, .hasChildren = false, .expanded = false}});
    std::vector<ui::Key> selected;
    tree->setOnSelect([&selected](ui::Key key) { selected.push_back(std::move(key)); });
    std::vector<std::string> chords;
    tree->setKeys({"Enter"}, [&chords](std::string const& chord) { chords.push_back(chord); });
    scene.settle();
    tree->focus();
    scene.key(Qt::Key_Return);
    CHECK(chords == std::vector<std::string>{"Enter"});
    CHECK(selected.empty());
    // The control: without the chord, Enter is the tree's own.
    tree->setKeys({}, [](std::string const&) {});
    scene.settle();
    scene.key(Qt::Key_Return);
    CHECK(selected.size() == 1);
}

namespace {

// Whether the handler that owns a probe was destroyed while it ran, as a handler that destroys its own widget would
// destroy a handler called in place.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the probe reports from its destructor
bool handlerRunning = false;
bool handlerFreedWhileRunning = false;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

struct HandlerProbe {
    HandlerProbe() = default;
    HandlerProbe(HandlerProbe const&) = delete;
    HandlerProbe& operator=(HandlerProbe const&) = delete;
    HandlerProbe(HandlerProbe&&) = delete;
    HandlerProbe& operator=(HandlerProbe&&) = delete;
    ~HandlerProbe() {
        if (handlerRunning) {
            handlerFreedWhileRunning = true;
        }
    }
};

}  // namespace

// Mutation: call the stored change handler in place (the handler is freed while it runs).
TEST_CASE("qt_quick widgets: a date-time input's change handler may destroy the input", "[qt_quick]") {
    Scene scene;
    std::unique_ptr<ui::DateTimeInputWidget> input =
        scene.backend().createDateTimeInput(nullptr, ui::DateMode::Date, 0);
    handlerRunning = false;
    handlerFreedWhileRunning = false;
    input->setOnChange([probe = std::make_shared<HandlerProbe>(), &input](std::optional<morph::time::Timestamp>) {
        handlerRunning = true;
        input.reset();
        handlerRunning = false;
    });
    scene.settle();
    scene.click(Scene::controlOf(*input));
    scene.type(QStringLiteral("2026-10-12"));
    scene.key(Qt::Key_Return);
    scene.settle();
    CHECK(input == nullptr);
    CHECK_FALSE(handlerFreedWhileRunning);
}

// Mutation: leave the field's `edited` flag set in setValue (leaving the field reports the value cut to the minute).
TEST_CASE("qt_quick widgets: a value set over a half-typed date-time edit is not reported back as an edit",
          "[qt_quick]") {
    using morph::time::DateTime;
    using namespace std::chrono;
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createDateTimeInput(column.get(), ui::DateMode::DateTime, 0);
    auto after = scene.backend().createButton(column.get());
    after->setLabel("next");
    std::vector<std::optional<morph::time::Timestamp>> changes;
    input->setOnChange([&changes](std::optional<morph::time::Timestamp> value) { changes.push_back(value); });
    scene.settle();
    scene.click(Scene::controlOf(*input));
    scene.type(QStringLiteral("2026-1"));
    input->setValue(
        morph::time::Timestamp{DateTime{year{2026}, month{10}, day{4}, hours{13}, minutes{5}, seconds{30}}});
    scene.settle();
    scene.key(Qt::Key_Tab);
    scene.settle();
    CHECK(changes.empty());
}

// Mutation (QML): leave the field's maximumLength at Qt's default (the value is cut at 32767 characters).
TEST_CASE("qt_quick widgets: a single-line input keeps a value past 32767 characters", "[qt_quick]") {
    Scene scene;
    auto input = scene.backend().createTextInput(nullptr, ui::TextInputMode::SingleLine);
    std::vector<std::size_t> lengths;
    input->setOnChange([&lengths](std::string const& text) { lengths.push_back(text.size()); });
    input->setText(std::string(40000, 'a'));
    scene.settle();
    CHECK(Scene::controlOf(*input).property("text").toString().size() == 40000);
    scene.click(Scene::controlOf(*input));
    scene.key(Qt::Key_End);
    scene.key(Qt::Key_Backspace);
    scene.settle();
    REQUIRE_FALSE(lengths.empty());
    CHECK(lengths.back() == 39999);
}

// Mutation: report the area's `text` (its no-break space comes back as a plain one).
TEST_CASE("qt_quick widgets: an edit of a multi-line input keeps the no-break spaces it did not touch", "[qt_quick]") {
    Scene scene;
    auto area = scene.backend().createTextInput(nullptr, ui::TextInputMode::Multiline);
    std::vector<std::string> changes;
    area->setOnChange([&changes](std::string const& text) { changes.push_back(text); });
    area->setText("a\u00a0b");
    scene.settle();
    scene.click(Scene::controlOf(*area));
    scene.key(Qt::Key_End, Qt::ControlModifier);
    scene.type(QStringLiteral("x"));
    scene.settle();
    REQUIRE_FALSE(changes.empty());
    CHECK(changes.back() == "a\u00a0bx");
}

// Mutation (QML): leave Tab to Qt's TextArea (it writes a tab into the value and keeps the focus).
TEST_CASE("qt_quick widgets: Tab in a multi-line input moves the focus on and writes nothing", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto area = scene.backend().createTextInput(column.get(), ui::TextInputMode::Multiline);
    auto after = scene.backend().createButton(column.get());
    after->setLabel("next");
    std::vector<std::string> changes;
    area->setOnChange([&changes](std::string const& text) { changes.push_back(text); });
    scene.settle();
    scene.click(Scene::controlOf(*area));
    scene.key(Qt::Key_Tab);
    scene.settle();
    CHECK(changes.empty());
    CHECK_FALSE(Scene::controlOf(*area).hasActiveFocus());
}

// Mutation (QML): leave a menu bar entry to Qt's ToolButton (Space only: Return does nothing).
TEST_CASE("qt_quick widgets: Return on a menu bar entry chooses it", "[qt_quick]") {
    Scene scene;
    auto menu = scene.backend().createMenu(nullptr, ui::MenuStyle::Bar);
    std::vector<std::vector<std::size_t>> paths;
    menu->setOnActivate([&paths](std::vector<std::size_t> path) { paths.push_back(std::move(path)); });
    menu->setItems({{.label = "File", .items = {{.label = "Open"}}}, {.label = "Wrap", .checked = true}});
    scene.settle();
    QList<QQuickItem*> const buttons = Scene::itemsOf(Scene::itemOf(*menu), "QQuickToolButton");
    REQUIRE(buttons.size() == 2);
    buttons.at(1)->forceActiveFocus();
    scene.key(Qt::Key_Return);
    scene.settle();
    CHECK(paths == std::vector<std::vector<std::size_t>>{{1}});
}

// Mutation (QML): the area without the Flickable it scrolls in (the end of the line runs past the field and stays
// there while the caret is at it).
TEST_CASE("qt_quick widgets: a multi-line input without wrapping scrolls sideways to its caret", "[qt_quick]") {
    Scene scene;
    auto column = scene.backend().createStack(nullptr, ui::Axis::Vertical);
    auto input = scene.backend().createTextInput(column.get(), ui::TextInputMode::Multiline);
    input->setLayout({.width = ui::Sizing::fixed(12), .height = {}});
    input->setWrap(false);
    input->setText(std::string(120, 'x'));
    scene.settle();
    auto* const view = Scene::itemOf(*input).findChild<QQuickItem*>(QStringLiteral("textView"));
    REQUIRE(view != nullptr);
    QQuickItem const& editor = Scene::controlOf(*input);
    CHECK(view->property("contentWidth").toReal() > view->width());
    CHECK(view->property("contentX").toReal() == 0);
    input->focus();
    scene.key(Qt::Key_End);
    scene.settle();
    REQUIRE(editor.property("cursorPosition").toInt() == 120);
    CHECK(view->property("contentX").toReal() > 0);
    QRectF const caret = editor.property("cursorRectangle").toRectF();
    qreal const shownAt = editor.mapToItem(view, caret.topLeft()).x();
    CHECK(shownAt >= 0);
    CHECK(shownAt <= view->width());
    scene.key(Qt::Key_Home);
    scene.settle();
    CHECK(editor.mapToItem(view, editor.property("cursorRectangle").toRectF().topLeft()).x() >= 0);
}
