// SPDX-License-Identifier: Apache-2.0
//
// The backend conformance suite (docs/spec/ui/backend_contract.md, "The conformance suite") run against the Qt Quick
// backend, on the real engine. The probe drives it as a user would where Qt Quick gives a way to: mouse clicks,
// presses, moves and releases sent to the window at a widget's place, and keys sent to the item with focus. A menu
// entry and a file drop go through the component's own entry point, which the menu's items and the drop area call.

#include <QAccessible>
#include <QAccessibleInterface>
#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJSValue>
#include <QMetaObject>
#include <QPoint>
#include <QPointF>
#include <QQmlContext>
#include <QQmlProperty>
#include <QQuickItem>
#include <QRectF>
#include <QTest>
#include <QVariantList>
#include <QVariantMap>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <morph/qt_quick/backend.hpp>
#include <morph/ui/backend.hpp>
#include <morph/ui/testing/backend_conformance.hpp>
#include <morph/ui/testing/keyboard_walk.hpp>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qt_quick/keys.hpp"
#include "qt_quick/kinds.hpp"
#include "qt_quick_harness.hpp"

namespace ui = morph::ui;
namespace detail = morph::qt_quick::detail;
using morph::qt_quick::testing::Scene;

namespace {

// How a probe breaks the contract on purpose. A suite that passes the Qt Quick backend measures something only if it
// fails a probe that drops the input or misreads what the widgets show.
enum class Fault : std::uint8_t {
    None,       // the Qt Quick probe
    DeadInput,  // no input reaches the window
    WrongText,  // every widget reads as showing other text
};

class QtProbe final : public ui::testing::WalkProbe {
public:
    explicit QtProbe(Fault fault = Fault::None) : _fault{fault} {}

    ui::IViewBackend& backend() override { return _scene.backend(); }
    morph::reactive::Runtime& runtime() override { return _scene.runtime(); }
    void settle() override { _scene.settle(); }

    std::string textOf(ui::Widget const& widget) override {
        settle();
        if (_fault == Fault::WrongText) {
            return "something else";
        }
        return base(widget).shownText();
    }

    // What the widget's accessible node, its `accessibleItem` or else its item, declares as `Accessible.description`.
    std::optional<std::string> descriptionOf(ui::Widget const& widget) override {
        settle();
        auto* node = qobject_cast<QQuickItem*>(base(widget).part("accessibleItem"));
        if (node == nullptr) {
            node = base(widget).item();
        }
        QQmlProperty const description{node, QStringLiteral("Accessible.description"), qmlContext(node)};
        return morph::qt_quick::detail::toUtf8(description.read().toString());
    }

    bool visibleOf(ui::Widget const& widget) override { return base(widget).ownVisible(); }
    bool enabledOf(ui::Widget const& widget) override { return base(widget).ownEnabled(); }

    std::size_t childCount(ui::ContainerWidget const& container) override { return core(container).children().size(); }

    ui::Widget* childAt(ui::ContainerWidget const& container, std::size_t index) override {
        auto const& children = core(container).children();
        return index < children.size() ? dynamic_cast<ui::Widget*>(children.at(index)) : nullptr;
    }

    void click(ui::Widget& widget) override {
        settle();
        QQuickItem const* target = Backend::itemOf(widget);
        if (auto const* const part =
                target != nullptr ? target->findChild<QQuickItem*>(QStringLiteral("action")) : nullptr) {
            target = part;
        }
        mouseClick(target);
    }

    void clickAt(ui::Widget& across, ui::Widget& along) override {
        settle();
        QQuickItem const* const column = Backend::itemOf(across);
        QQuickItem const* const line = Backend::itemOf(along);
        if (column == nullptr || line == nullptr || !column->isVisible() || _fault == Fault::DeadInput) {
            return;
        }
        QTest::mouseClick(&_scene.window(), Qt::LeftButton, {},
                          QPoint{Scene::centreOf(*column).x(), Scene::centreOf(*line).y()});
        settle();
    }

    void type(ui::Widget& widget, std::string_view text) override {
        settle();
        detail::ItemBase const& field = base(widget);
        QQuickItem const* const control = field.focusTarget();
        if (control == nullptr || !control->isVisible() || _fault == Fault::DeadInput) {
            return;
        }
        mouseClick(control);
        _scene.key(Qt::Key_A, Qt::ControlModifier);
        if (text.empty()) {
            _scene.key(Qt::Key_Delete);
        } else {
            _scene.enter(morph::qt_quick::detail::toQString(text));
        }
    }

    void dragTo(ui::Widget& source, ui::Widget& target, ui::DropPosition position) override {
        settle();
        QQuickItem const* const from = Backend::itemOf(source);
        QQuickItem const* const to = Backend::itemOf(target);
        if (from == nullptr || to == nullptr || !from->isVisible() || _fault == Fault::DeadInput) {
            return;
        }
        QPoint const start = Scene::centreOf(*from);
        QPoint end = Scene::centreOf(*to);
        if (position != ui::DropPosition::Into) {
            // The leading or the trailing tenth of the target along its list's axis.
            double const along = position == ui::DropPosition::Before ? 0.1 : 0.9;
            if (to->property("listAxis").toInt() == 1) {
                end.setX(to->mapToScene(QPointF{to->width() * along, 0}).toPoint().x());
            } else {
                end.setY(to->mapToScene(QPointF{0, to->height() * along}).toPoint().y());
            }
        }
        QTest::mousePress(&_scene.window(), Qt::LeftButton, {}, start);
        constexpr int steps = 10;
        for (int step = 1; step <= steps; ++step) {
            QPoint const at = start + ((end - start) * step / steps);
            QTest::mouseMove(&_scene.window(), at);
        }
        QTest::mouseRelease(&_scene.window(), Qt::LeftButton, {}, end);
        settle();
    }

    void dismiss(ui::Widget& widget) override {
        settle();
        if (_fault == Fault::DeadInput) {
            return;
        }
        if (auto const* const banner = dynamic_cast<detail::BannerImpl*>(&widget)) {
            QQuickItem const* const item = banner->item();
            mouseClick(item != nullptr ? item->findChild<QQuickItem*>(QStringLiteral("dismiss")) : nullptr);
            return;
        }
        if (auto const* const badge = dynamic_cast<detail::BadgeImpl const*>(&widget)) {
            QQuickItem const* const item = badge->item();
            mouseClick(item != nullptr ? item->findChild<QQuickItem*>(QStringLiteral("remove")) : nullptr);
            return;
        }
        _scene.key(Qt::Key_Escape);
    }

    void selectRows(ui::Widget& table, std::vector<std::size_t> const& rows) override {
        settle();
        auto const& children = core(dynamic_cast<ui::ContainerWidget&>(table)).children();
        bool first = true;
        for (std::size_t const row : rows) {
            if (row < children.size()) {
                Qt::KeyboardModifiers const modifiers = first ? Qt::NoModifier : Qt::ControlModifier;
                mouseClick(children.at(row)->item(), modifiers);
            }
            first = false;
        }
    }

    void clickRow(ui::Widget& table, std::size_t row, ui::RowClick click) override {
        settle();
        auto const& children = core(dynamic_cast<ui::ContainerWidget&>(table)).children();
        if (row >= children.size()) {
            return;
        }
        Qt::KeyboardModifiers modifiers = Qt::NoModifier;
        if (click == ui::RowClick::Toggle) {
            modifiers = Qt::ControlModifier;
        } else if (click == ui::RowClick::Range) {
            modifiers = Qt::ShiftModifier;
        }
        mouseClick(children.at(row)->item(), modifiers);
    }

    // A mouse click on the column's header label.
    void clickHeader(ui::Widget& table, std::size_t column, ui::HeaderClick click) override {
        settle();
        mouseClick(named(table, QStringLiteral("header%1").arg(column)),
                   click == ui::HeaderClick::Shift ? Qt::ShiftModifier : Qt::NoModifier);
    }

    // A right click on the header, or a click on the `⋯`, opens the menu; its entries are read back from the open
    // popup, and Esc must close it. A menu that does not open, or does not close on Esc, reads as none.
    std::vector<ui::MenuEntry> headerMenu(ui::Widget& table, std::optional<std::size_t> column) override {
        QObject const* const menu = openMenu(table, column);
        std::vector<ui::MenuEntry> entries;
        if (menu == nullptr) {
            return entries;
        }
        for (QVariant const& entry : listOf(menu->property("level"))) {
            QVariantMap const map = entry.toMap();
            entries.push_back(ui::MenuEntry{.label = detail::toUtf8(map.value(QStringLiteral("label")).toString()),
                                            .enabled = map.value(QStringLiteral("enabled")).toBool(),
                                            .separator = map.value(QStringLiteral("separator")).toBool()});
        }
        _scene.key(Qt::Key_Escape);
        if (menu->property("opened").toBool()) {
            return {};
        }
        return entries;
    }
    // The menu opened as `headerMenu` opens it, then a click on each level's entry in the open popup.
    void chooseHeaderMenuEntry(ui::Widget& table, std::optional<std::size_t> column,
                               std::vector<std::size_t> const& path) override {
        QObject const* const menu = openMenu(table, column);
        if (menu == nullptr) {
            return;
        }
        for (std::size_t const index : path) {
            auto* const entries = menu->property("contentItem").value<QQuickItem*>();
            QQuickItem const* const entry =
                entries == nullptr ? nullptr : namedUnder(*entries, QStringLiteral("menuEntry%1").arg(index));
            if (entry == nullptr || !menu->property("opened").toBool()) {
                return;
            }
            mouseClick(entry);
        }
    }
    // A drag of the header onto the header at the place asked for: the column the table shows there.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the interface fixes the order: the column, then the position it moves to.
    void moveColumn(ui::Widget& table, std::size_t column, std::size_t position) override {
        settle();
        QVariantList const visible = Backend::itemOf(table)->property("visibleColumns").toList();
        auto const place = static_cast<qsizetype>(position);
        int target = static_cast<int>(position);
        if (!visible.isEmpty()) {
            target = place < visible.size() ? visible.at(place).toInt() : -1;
        }
        QQuickItem const* const from = named(table, QStringLiteral("header%1").arg(column));
        QQuickItem const* const to = target < 0 ? nullptr : named(table, QStringLiteral("header%1").arg(target));
        if (from == nullptr || to == nullptr || !from->isVisible() || _fault == Fault::DeadInput) {
            return;
        }
        QPoint const start = Scene::centreOf(*from);
        QPoint const end = Scene::centreOf(*to);
        QTest::mousePress(&_scene.window(), Qt::LeftButton, {}, start);
        constexpr int steps = 10;
        for (int step = 1; step <= steps; ++step) {
            QTest::mouseMove(&_scene.window(), start + ((end - start) * step / steps));
        }
        QTest::mouseRelease(&_scene.window(), Qt::LeftButton, {}, end);
        settle();
    }
    void pressFilter(ui::Widget& table, std::size_t column) override {
        settle();
        mouseClick(named(table, QStringLiteral("filter%1").arg(column)));
    }
    void pressGroupFilter(ui::Widget& table, std::size_t group) override {
        settle();
        mouseClick(named(table, QStringLiteral("groupFilter%1").arg(group)));
    }
    std::string headerText(ui::Widget const& table, std::size_t column) override {
        settle();
        QQuickItem const* const header = named(table, QStringLiteral("header%1").arg(column));
        if (header == nullptr || _fault == Fault::WrongText) {
            return _fault == Fault::WrongText ? "?" : "";
        }
        return detail::toUtf8(header->property("text").toString());
    }
    std::string headerName(ui::Widget const& table, std::size_t column) override {
        return accessibleText(named(table, QStringLiteral("header%1").arg(column)), QAccessible::Name);
    }
    std::string headerDescription(ui::Widget const& table, std::size_t column) override {
        return accessibleText(named(table, QStringLiteral("header%1").arg(column)), QAccessible::Description);
    }
    std::string clipboardText() override { return detail::toUtf8(QGuiApplication::clipboard()->text()); }

    std::vector<std::size_t> selectedRows(ui::Widget const& table) override {
        settle();
        std::vector<std::size_t> rows;
        auto const& children = core(dynamic_cast<ui::ContainerWidget const&>(table)).children();
        for (std::size_t index = 0; index < children.size(); ++index) {
            if (detail::TableImpl::marked(*children.at(index))) {
                rows.push_back(index);
            }
        }
        return rows;
    }

    void moveCursor(ui::Widget& field, std::size_t position) override {
        settle();
        auto const* const input = dynamic_cast<detail::TextInputImpl*>(&field);
        if (input == nullptr || _fault == Fault::DeadInput) {
            return;
        }
        // Home, then one Right per character up to the byte offset, as the arrow keys move it.
        input->takeFocus();
        _scene.standardKey(QKeySequence::MoveToStartOfLine);
        QString const text = morph::qt_quick::detail::toQString(input->shownText());
        qsizetype characters = 0;
        while (characters < text.size() && std::cmp_less_equal(text.left(characters + 1).toUtf8().size(), position)) {
            ++characters;
        }
        for (qsizetype step = 0; step < characters; ++step) {
            _scene.key(Qt::Key_Right);
        }
    }

    std::size_t cursorOf(ui::Widget const& field) override {
        auto const* const input = dynamic_cast<detail::TextInputImpl const*>(&field);
        return input != nullptr ? input->cursor() : 0;
    }

    void press(ui::Widget& focused, std::string_view chord) override {
        settle();
        if (_fault == Fault::DeadInput) {
            return;
        }
        base(focused).takeFocus();
        settle();
        std::optional<QKeyCombination> const key = detail::chordKey(chord);
        REQUIRE(key.has_value());
        _scene.key(key->key(), key->keyboardModifiers());
    }

    bool hasFocus(ui::Widget const& widget) override {
        settle();
        QQuickItem const* const target = base(widget).focusTarget();
        return target != nullptr && target->hasActiveFocus();
    }

    // Types into the search line the open list gave the focus.
    void searchSelect(ui::Widget& select, std::string_view text) override {
        settle();
        if (!base(select).read("listOpen").toBool() || _fault == Fault::DeadInput) {
            return;
        }
        _scene.key(Qt::Key_A, Qt::ControlModifier);
        _scene.enter(morph::qt_quick::detail::toQString(text));
        settle();
    }

    // Moves the highlight there by the keys and chooses it with Enter.
    void chooseListed(ui::Widget& select, std::size_t row) override {
        settle();
        detail::ItemBase const& field = base(select);
        if (!field.read("listOpen").toBool() || _fault == Fault::DeadInput) {
            return;
        }
        for (int steps = 0; steps < 20 && field.read("highlightedRow").toInt() != static_cast<int>(row); ++steps) {
            _scene.key(field.read("highlightedRow").toInt() < static_cast<int>(row) ? Qt::Key_Down : Qt::Key_Up);
        }
        _scene.key(Qt::Key_Return);
        settle();
    }

    [[nodiscard]] std::vector<std::string> listedRows(ui::Widget const& select) override {
        detail::ItemBase const& field = base(select);
        QVariantList const rows = field.read("rows").toList();
        QVariantList const places = field.read("places").toList();
        std::vector<std::string> out;
        for (qsizetype at = 0; at < rows.size(); ++at) {
            QVariantMap const row = rows.at(at).toMap();
            int const place = places.value(at).toInt();
            out.push_back((row.value(QStringLiteral("heading")).toBool() ? "# " : "") +
                          detail::toUtf8(row.value(QStringLiteral("spoken")).toString()) +
                          (place > 0 ? " [" + std::to_string(place) + "]" : ""));
        }
        return out;
    }

    void chooseMenuEntry(ui::Widget& menu, std::vector<std::size_t> const& path) override {
        settle();
        auto const* const impl = dynamic_cast<detail::MenuImpl const*>(&menu);
        if (impl != nullptr && impl->reachable() && _fault != Fault::DeadInput) {
            impl->choose(path);
        }
        settle();
    }

    void expand(ui::Widget& section, bool open) override {
        settle();
        detail::ItemBase const& collapsible = base(section);
        if (collapsible.read("open").toBool() == open) {
            return;
        }
        QQuickItem const* const item = collapsible.item();
        mouseClick(item != nullptr ? item->findChild<QQuickItem*>(QStringLiteral("toggle")) : nullptr);
    }

    void dropFiles(ui::Widget& zone, std::vector<std::string> const& paths) override {
        settle();
        auto const* const impl = dynamic_cast<detail::DropZoneImpl const*>(&zone);
        if (impl != nullptr && _fault != Fault::DeadInput) {
            static_cast<void>(impl->offer(paths));
        }
        settle();
    }

    // In units: pixels over the theme's unit width and height.
    std::optional<ui::testing::WidgetBounds> boundsOf(ui::Widget const& widget) override {
        settle();
        QQuickItem const* const item = base(widget).item();
        auto const* const theme =
            _scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
        if (item == nullptr || theme == nullptr) {
            return std::nullopt;
        }
        if (!item->isVisible()) {
            return ui::testing::WidgetBounds{};  // a hidden item is drawn nowhere, whatever size it keeps
        }
        qreal const unitWidth = theme->property("unitWidth").toReal();
        qreal const unitHeight = theme->property("unitHeight").toReal();
        QPointF const corner = item->mapToScene(QPointF{0, 0});
        return ui::testing::WidgetBounds{.x = corner.x() / unitWidth,
                                         .y = corner.y() / unitHeight,
                                         .width = item->width() / unitWidth,
                                         .height = item->height() / unitHeight};
    }

    ui::Widget const* targetOf(ui::SpotlightWidget const& spotlight) override {
        auto const* const impl = dynamic_cast<detail::SpotlightImpl const*>(&spotlight);
        detail::ItemBase const* const ringed = impl == nullptr ? nullptr : impl->ringed();
        return ringed == nullptr ? nullptr : dynamic_cast<ui::Widget const*>(ringed);
    }

    // In units: the Text's label, offset inside the item by its alignment within the label's width.
    std::optional<ui::testing::WidgetBounds> textExtentOf(ui::Widget const& widget) override {
        settle();
        QQuickItem const* const item = base(widget).item();
        auto const* const theme =
            _scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
        if (item == nullptr || theme == nullptr) {
            return std::nullopt;
        }
        QQuickItem const* label = nullptr;
        for (QQuickItem const* const child : item->findChildren<QQuickItem*>()) {
            if (child->inherits("QQuickText") && child->property("text") == item->property("text")) {
                label = child;
                break;
            }
        }
        if (label == nullptr) {
            return std::nullopt;
        }
        qreal const unitWidth = theme->property("unitWidth").toReal();
        qreal const unitHeight = theme->property("unitHeight").toReal();
        qreal const content = label->property("contentWidth").toReal();
        int const alignment = label->property("effectiveHorizontalAlignment").toInt();
        qreal const spare = label->width() - content;
        qreal shift = 0;
        if (alignment == 2) {  // Text.AlignRight
            shift = spare;
        } else if (alignment == 4) {  // Text.AlignHCenter
            shift = spare / 2;
        }
        QPointF const corner = label->mapToScene(QPointF{shift, 0});
        return ui::testing::WidgetBounds{.x = corner.x() / unitWidth,
                                         .y = corner.y() / unitHeight,
                                         .width = content / unitWidth,
                                         .height = label->height() / unitHeight};
    }

    void pressKey(std::string_view chord) override {
        settle();
        std::optional<QKeyCombination> const key = detail::chordKey(chord);
        REQUIRE(key.has_value());
        if (_fault == Fault::DeadInput) {
            return;
        }
        // A character arrives with its text, as a keyboard sends it.
        if (chord.size() == 1) {
            _scene.type(detail::toQString(chord));
        } else {
            _scene.key(key->key(), key->keyboardModifiers());
        }
    }

    // One wheel event a notch, at the middle of what the widget shows in the window, and then the time a Flickable
    // takes to come to rest.
    void wheel(ui::Widget& over, int steps) override {
        settle();
        QQuickItem const* const item = base(over).item();
        if (item == nullptr || !item->isVisible() || _fault == Fault::DeadInput) {
            return;
        }
        constexpr int notch = 120;
        QRectF const shown = item->mapRectToScene(QRectF{0, 0, item->width(), item->height()})
                                 .intersected(QRectF{0, 0, static_cast<qreal>(_scene.window().width()),
                                                     static_cast<qreal>(_scene.window().height())});
        QPointF const at = shown.center();
        for (int step = 0; step < std::abs(steps); ++step) {
            QWheelEvent event{at,
                              _scene.window().mapToGlobal(at),
                              QPoint{},
                              QPoint{0, steps > 0 ? -notch : notch},
                              Qt::NoButton,
                              Qt::NoModifier,
                              Qt::NoScrollPhase,
                              false};
            // Notches a hand would turn: a Flickable takes its speed from the time between them.
            _wheelTime += 100;
            event.setTimestamp(_wheelTime);
            QCoreApplication::sendEvent(&_scene.window(), &event);
            REQUIRE(QTest::qWaitFor([this] { return !scrolling(*_scene.window().contentItem()); }));
        }
        settle();
    }

    ui::testing::WidgetBounds surface() override {
        return unitsOf(
            QRectF{0, 0, static_cast<qreal>(_scene.window().width()), static_cast<qreal>(_scene.window().height())});
    }

    // A header that sorts is a Tab stop, so Shift+Tab reaches it, going round the window when it must.
    bool walkToHeader(ui::Widget& table, std::size_t column) override {
        settle();
        QQuickItem const* const header = named(table, QStringLiteral("header%1").arg(column));
        constexpr int most = 60;
        for (int press = 0; press < most && header != nullptr && !header->hasActiveFocus(); ++press) {
            pressKey("Shift+Tab");
        }
        return header != nullptr && header->hasActiveFocus();
    }

    std::optional<ui::testing::WidgetBounds> headerBoundsOf(ui::Widget const& table, std::size_t column) override {
        settle();
        QQuickItem const* const header = named(table, QStringLiteral("header%1").arg(column));
        if (header == nullptr || !header->isVisible()) {
            return std::nullopt;
        }
        return unitsOf(header->mapRectToScene(QRectF{0, 0, header->width(), header->height()}));
    }

    // The row whose highlight frame is shown.
    std::optional<std::size_t> highlightedRow(ui::Widget const& table) override {
        settle();
        auto const& children = core(dynamic_cast<ui::ContainerWidget const&>(table)).children();
        for (std::size_t row = 0; row < children.size(); ++row) {
            QQuickItem const* const item = children.at(row)->item();
            QQuickItem const* const frame =
                item == nullptr ? nullptr : item->findChild<QQuickItem*>(QStringLiteral("highlightFrame"));
            if (frame != nullptr && frame->isVisible()) {
                return row;
            }
        }
        return std::nullopt;
    }

private:
    using Backend = morph::qt_quick::Backend;

    // A rectangle of the window in units: pixels over the theme's unit width and height.
    ui::testing::WidgetBounds unitsOf(QRectF const& pixels) {
        auto const* const theme =
            _scene.engine().singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
        REQUIRE(theme != nullptr);
        qreal const unitWidth = theme->property("unitWidth").toReal();
        qreal const unitHeight = theme->property("unitHeight").toReal();
        return {.x = pixels.x() / unitWidth,
                .y = pixels.y() / unitHeight,
                .width = pixels.width() / unitWidth,
                .height = pixels.height() / unitHeight};
    }

    // Whether a Flickable under @p root is still moving.
    static bool scrolling(QQuickItem& root) {
        auto const flickables = Scene::itemsOf(root, "QQuickFlickable");
        return std::ranges::any_of(flickables,
                                   [](QQuickItem const* item) { return item->property("moving").toBool(); });
    }

    // The item named @p name under the table's item: the headers are a Repeater's delegates, items under the table's
    // item and not QObject children of it.
    QQuickItem* named(ui::Widget const& table, QString const& name) {
        QList<QQuickItem*> pending{Backend::itemOf(table)};
        while (!pending.isEmpty()) {
            QQuickItem* const item = pending.takeLast();
            if (item == nullptr) {
                continue;
            }
            if (item->objectName() == name) {
                return item;
            }
            for (QQuickItem* const child : item->childItems()) {
                pending.append(child);
            }
        }
        return nullptr;
    }

    // What assistive technology reads of an item.
    std::string accessibleText(QQuickItem* item, QAccessible::Text text) {
        settle();
        if (item == nullptr) {
            return {};
        }
        bool const wasActive = QAccessible::isActive();
        QAccessible::setActive(true);
        QAccessibleInterface const* const found = QAccessible::queryAccessibleInterface(item);
        std::string const read = found == nullptr ? std::string{} : detail::toUtf8(found->text(text));
        QAccessible::setActive(wasActive);
        return read;
    }

    // A list a QML `var` property holds, which reaches C++ as a JavaScript value.
    static QVariantList listOf(QVariant const& value) {
        QVariant const plain =
            value.metaType() == QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
        return plain.toList();
    }

    // The item named @p name under @p root, depth first; null when none is.
    static QQuickItem* namedUnder(QQuickItem& root, QString const& name) {
        QList<QQuickItem*> pending{&root};
        while (!pending.isEmpty()) {
            QQuickItem* const item = pending.takeLast();
            if (item->objectName() == name) {
                return item;
            }
            pending.append(item->childItems());
        }
        return nullptr;
    }

    // The column's menu by a right click on its header, or the table's by a click on the `⋯`; the popup, once it is
    // open and shows entries, or null.
    QObject* openMenu(ui::Widget& table, std::optional<std::size_t> column) {
        settle();
        if (_fault == Fault::DeadInput) {
            return nullptr;
        }
        if (column) {
            QQuickItem const* const header = named(table, QStringLiteral("header%1").arg(*column));
            if (header == nullptr || !header->isVisible()) {
                return nullptr;
            }
            QTest::mouseClick(&_scene.window(), Qt::RightButton, {}, Scene::centreOf(*header));
            settle();
        } else {
            mouseClick(named(table, QStringLiteral("tableMenuButton")));
        }
        auto* const menu = Backend::itemOf(table)->findChild<QObject*>(QStringLiteral("configMenu"));
        bool const open =
            menu != nullptr && menu->property("opened").toBool() && !listOf(menu->property("level")).isEmpty();
        return open ? menu : nullptr;
    }

    static detail::ItemBase const& base(ui::Widget const& widget) {
        detail::ItemBase const* const found = detail::baseOf(widget);
        REQUIRE(found != nullptr);
        return *found;
    }

    static detail::ContainerCore const& core(ui::ContainerWidget const& container) {
        auto const* const found = dynamic_cast<detail::ContainerCore const*>(&container);
        REQUIRE(found != nullptr);
        return *found;
    }

    // A real click, at the item's centre; an item the user cannot see takes none.
    void mouseClick(QQuickItem const* item, Qt::KeyboardModifiers modifiers = {}) {
        if (item == nullptr || !item->isVisible() || _fault == Fault::DeadInput) {
            return;
        }
        _scene.click(*item, modifiers);
    }

    // The time of the last wheel event, in milliseconds.
    quint64 _wheelTime = 1000;
    Fault _fault;
    Scene _scene;
};

std::set<std::string_view> failingCases(Fault fault) {
    std::set<std::string_view> failing;
    for (auto const& testCase : ui::testing::conformanceCases()) {
        QtProbe probe{fault};
        if (testCase.run(probe).has_value()) {
            failing.insert(testCase.name);
        }
    }
    return failing;
}

}  // namespace

TEST_CASE("qt_quick conformance: the Qt Quick backend passes every case", "[qt_quick][conformance]") {
    for (auto const& testCase : ui::testing::conformanceCases()) {
        QtProbe probe;
        std::optional<std::string> const failure = testCase.run(probe);
        INFO(std::string{testCase.name} + ": " + failure.value_or("passed"));
        CHECK_FALSE(failure.has_value());
    }
}

TEST_CASE("qt_quick conformance: the Qt Quick backend passes every layout case", "[qt_quick][conformance]") {
    for (auto const& testCase : ui::testing::layoutConformanceCases()) {
        QtProbe probe;
        std::optional<std::string> const failure = testCase.run(probe);
        INFO(std::string{testCase.name} + ": " + failure.value_or("passed"));
        CHECK_FALSE(failure.has_value());
    }
}

TEST_CASE("qt_quick conformance: the Qt Quick backend passes every spotlight case", "[qt_quick][conformance][tours]") {
    for (auto const& testCase : ui::testing::spotlightConformanceCases()) {
        QtProbe probe;
        std::optional<std::string> const failure = testCase.run(probe);
        INFO(std::string{testCase.name} + ": " + failure.value_or("passed"));
        CHECK_FALSE(failure.has_value());
    }
}

// A probe that delivers no input, or misreads every text, must fail the cases that check input and text: otherwise
// the passes above say nothing about the Qt Quick backend.
TEST_CASE("qt_quick conformance: the suite flags a probe that drops input or misreads text",
          "[qt_quick][conformance]") {
    std::set<std::string_view> const deadInput = failingCases(Fault::DeadInput);
    for (std::string_view const name :
         {"a click runs the button's action once",
          "typing reaches onChange and a value set by the application is not echoed",
          "a drag onto an accepting target delivers the key",
          "a Table reports a user's selection as exactly the existing rows selected",
          "a chord goes to the innermost widget that declares it",
          "a menu reports only an enabled entry without a submenu", "a dismissed banner reports it and stays shown",
          "a closed collapsible's content takes no input, its header does",
          "a drop zone takes a drop whole or refuses it whole"}) {
        INFO(name);
        CHECK(deadInput.contains(name));
    }
    std::set<std::string_view> const wrongText = failingCases(Fault::WrongText);
    for (std::string_view const name :
         {"a Text shows its constant text", "a bound Text updates once per batch and not for an equal write"}) {
        INFO(name);
        CHECK(wrongText.contains(name));
    }
}

// Mutation: let `follow` in MorphReveal.js return at once.
TEST_CASE("qt_quick conformance: the Qt Quick backend passes every step of the keyboard and scrolling walk",
          "[qt_quick][conformance][walk]") {
    std::vector<std::string> const problems =
        ui::testing::walkProblems([] { return std::make_unique<QtProbe>(); }, {});
    for (std::string const& problem : problems) {
        UNSCOPED_INFO(problem);
    }
    CHECK(problems.empty());
}

// A walk that no key and no wheel reaches walks nothing, so every case must fail then.
TEST_CASE("qt_quick conformance: every step of the walk flags a front end that no input reaches",
          "[qt_quick][conformance][walk]") {
    for (auto const& walkCase : ui::testing::walkCases()) {
        QtProbe probe{Fault::DeadInput};
        INFO(walkCase.name);
        CHECK(walkCase.run(probe).has_value());
    }
}
