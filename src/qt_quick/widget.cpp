// SPDX-License-Identifier: Apache-2.0

#include "qt_quick/widget.hpp"

#include <QAccessible>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QMetaProperty>
#include <QPointer>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickWindow>
#include <QStringList>
#include <QVariantList>
#include <algorithm>
#include <array>
#include <iterator>
#include <morph/ui/detail/chord.hpp>
#include <optional>
#include <utility>

#include "qt_quick/keys.hpp"
#include "qt_quick/settler.hpp"

namespace morph::qt_quick::detail {

namespace {

// Has the field @p focused is in report what was typed in it, when it is inside @p ancestor: a chord that saves then
// saves it. Escape is how an edit is given up: `giveUpFocusedEdit`.
void commitFocusedEdit(QQuickItem const& ancestor, QQuickItem* focused) {
    for (QQuickItem* at = focused; at != nullptr && at != &ancestor; at = at->parentItem()) {
        if (at->metaObject()->indexOfMethod("commitEdit()") >= 0) {
            if (ancestor.isAncestorOf(at)) {
                QMetaObject::invokeMethod(at, "commitEdit", Qt::DirectConnection);
            }
            return;
        }
    }
}

// Has the field @p focused is in report nothing by what the Escape being handled runs, also when that hides it or
// takes the focus on a later turn.
void giveUpFocusedEdit(QQuickItem* focused) {
    for (QQuickItem* at = focused; at != nullptr; at = at->parentItem()) {
        if (at->metaObject()->indexOfMethod("giveUpEdit()") >= 0) {
            QMetaObject::invokeMethod(at, "giveUpEdit", Qt::DirectConnection);
            return;
        }
    }
}

Q_LOGGING_CATEGORY(lcLayout, "morph.layout")

}  // namespace

void keepFocusedEdit(QQuickItem* focused) {
    for (QQuickItem* at = focused; at != nullptr; at = at->parentItem()) {
        if (at->metaObject()->indexOfMethod("keepEdit()") >= 0) {
            QMetaObject::invokeMethod(at, "keepEdit", Qt::DirectConnection);
            return;
        }
    }
}

void reportOverflow(QVariant const& payload) {
    QVariantMap const map = payload.toMap();
    QString const where = map.value(QStringLiteral("where")).toString();
    int const need = map.value(QStringLiteral("need")).toInt();
    int const have = map.value(QStringLiteral("have")).toInt();
    QString const child = map.value(QStringLiteral("child")).toString();
    if (map.value(QStringLiteral("table")).toBool()) {
        qCWarning(lcLayout).noquote() << where << "scrolls sideways: its columns need" << need << "px and it has"
                                      << have << "px";
        return;
    }
    QString const cause = child.isEmpty() ? QStringLiteral("its children neither wrap nor shrink")
                                          : QStringLiteral("`%1` and its siblings neither wrap nor shrink").arg(child);
    qCWarning(lcLayout).noquote() << where << "needs" << need << "px and has" << have << "px:" << cause;
}

QStringList toStringList(std::vector<std::string> const& texts) {
    QStringList list;
    list.reserve(static_cast<qsizetype>(texts.size()));
    for (std::string const& text : texts) {
        list.append(toQString(text));
    }
    return list;
}

ItemBase* baseOf(ui::Widget const& widget) noexcept {
    return dynamic_cast<ItemBase*>(const_cast<ui::Widget*>(&widget));  // NOLINT(cppcoreguidelines-pro-type-const-cast)
}

ContainerCore* containerOf(ui::ContainerWidget* widget) noexcept { return dynamic_cast<ContainerCore*>(widget); }

ItemBase::ItemBase(Context& context, QString const& type, ui::ContainerWidget* parent, QVariantMap initial)
    : ItemBase{context, context.make(type, std::move(initial)), parent} {}

std::vector<ItemBase*> liveWidgets() {
    std::vector<ItemBase*> out;
    for (Context* const context : Context::all()) {
        auto const& widgets = context->widgets().all();
        out.insert(out.end(), widgets.begin(), widgets.end());
    }
    return out;
}

ItemBase* findWidget(QString const& testId) noexcept {
    for (Context* const context : Context::all()) {
        for (ItemBase* const widget : context->widgets().all()) {
            if (widget->item() != nullptr && widget->item()->objectName() == testId) {
                return widget;
            }
        }
    }
    return nullptr;
}

ItemBase::ItemBase(Context& context, Context::Made made, ui::ContainerWidget* parent)
    : _context{&context}, _item{made.item}, _relay{made.relay} {
    context.widgets().add(*this);
    ContainerCore* const container = parent != nullptr ? containerOf(parent) : &context.roots();
    if (container != nullptr) {
        _container = container;
        container->adopt(*this);
    }
}

ItemBase::ItemBase(Context& context, QString const& type, ContainerCore& container)
    : _context{&context}, _relay{nullptr}, _container{&container} {
    Context::Made const made = context.make(type, {});
    _item = made.item;
    _relay = made.relay;
    context.widgets().add(*this);
    container.adopt(*this);
}

ItemBase::~ItemBase() {
    _relay->kill();
    if (_item != nullptr) {
        // What was asked for it calls this widget.
        _context->settler().forget(*_item);
    }
    _context->widgets().remove(*this);
    if (_container != nullptr) {
        _container->release(*this);
    }
    if (QQuickItem* const item = _item) {
        item->setVisible(false);
        item->setParentItem(nullptr);
        item->deleteLater();
    }
}

void ItemBase::detachedFrom(ContainerCore const& container) noexcept {
    if (_container == &container) {
        _container = nullptr;
    }
}

QVariant ItemBase::read(char const* name) const {
    if (_item == nullptr) {
        return {};
    }
    return _item->property(name);
}

void ItemBase::write(char const* name, QVariant const& value) const {
    if (_item == nullptr) {
        return;
    }
    QMetaObject const* const meta = _item->metaObject();
    int const index = meta->indexOfProperty(name);
    // A name the item does not declare would become a dynamic property no binding reads: refused and reported.
    if (index < 0) {
        _context->undeclared(*_item, name);
        return;
    }
    store(meta->property(index), name, value);
}

void ItemBase::offer(char const* name, QVariant const& value) const {
    if (_item == nullptr) {
        return;
    }
    QMetaObject const* const meta = _item->metaObject();
    if (int const index = meta->indexOfProperty(name); index >= 0) {
        store(meta->property(index), name, value);
    }
}

void ItemBase::store(QMetaProperty const& property, char const* name, QVariant const& value) const {
    // Read and written through the property found, not by name: each search by name walks the item's meta-object
    // chain, which a MorphUi item extends by dozens of properties.
    if (property.read(_item) == value) {
        return;
    }
    ++_context->counts().writes;
    if (property.isWritable()) {
        property.write(_item, value);
    } else {
        // By name, for the warning Qt gives a write to a property that cannot be written.
        _item->setProperty(name, value);
    }
}

QObject* ItemBase::part(char const* name) const {
    return _item != nullptr ? _item->property(name).value<QObject*>() : nullptr;
}

void ItemBase::showVisible(bool visible) {
    _visible = visible;
    if (_item != nullptr) {
        _item->setVisible(visible && !covered());
    }
}

void ItemBase::cover(bool covered) {
    _covered = covered;
    if (_item != nullptr) {
        _item->setVisible(_visible && !this->covered());
    }
}

void ItemBase::coverBySpan(bool covered) {
    _spanCovered = covered;
    if (_item != nullptr) {
        _item->setVisible(_visible && !this->covered());
    }
}

void ItemBase::showEnabled(bool enabled) {
    _enabled = enabled;
    if (_item != nullptr) {
        _item->setEnabled(enabled);
    }
}

void ItemBase::showLayout(ui::LayoutHints const& hints) const {
    write("widthKind", static_cast<int>(hints.width.kind));
    write("widthAmount", hints.width.amount);
    write("heightKind", static_cast<int>(hints.height.kind));
    write("heightAmount", hints.height.amount);
    // A bound or an alignment given must reach the item, and one it cannot take is reported; an absent one is
    // offered, so a component that declares neither is not reported for a node that has none.
    if (hints.alignSelf) {
        write("alignSelf", static_cast<int>(*hints.alignSelf));
    } else {
        offer("alignSelf", -1);
    }
    if (hints.bleed) {
        write("bleed", true);
    } else {
        offer("bleed", false);
    }
    for (auto const& [name, bound] :
         {std::pair{"minWidthUnits", hints.minWidth}, std::pair{"maxWidthUnits", hints.maxWidth},
          std::pair{"minHeightUnits", hints.minHeight}, std::pair{"maxHeightUnits", hints.maxHeight}}) {
        if (bound) {
            write(name, *bound);
        } else {
            offer(name, -1);
        }
    }
}

void ItemBase::showDragKey(std::optional<ui::Key> const& key) const {
    QString text;
    if (key) {
        text = encodeKey(*key);
    }
    write("dragKey", text);
}

void ItemBase::takeDrops(std::function<bool(ui::Key const&)> accepts,
                         std::function<void(ui::Key, ui::DropPosition)> onDrop,
                         ui::DropPositions const& positions) const {
    write("dropEnabled", static_cast<bool>(onDrop));
    // The split of the target is `ui::dropPositionAt`'s alone: QML asks whether the position it names is the one the
    // pointer, a fraction of the way along the list's axis, would drop at.
    _relay->answer(QStringLiteral("dropPositionIs"), [positions](QVariant const& payload) {
        QVariantList const parts = payload.toList();
        return ui::dropPositionAt(positions, parts.value(1).toDouble()) ==
               ui::dropPositionNamed(parts.value(0).toString().toStdString());
    });
    _relay->answer(QStringLiteral("accepts"), [accepts](QVariant const& payload) {
        std::optional<ui::Key> const key = decodeKey(payload.toString());
        return key.has_value() && accepts && accepts(*key);
    });
    _relay->on(QStringLiteral("drop"),
               [accepts = std::move(accepts), onDrop = std::move(onDrop), positions](QVariant const& payload) {
                   QVariantList const parts = payload.toList();
                   std::optional<ui::Key> const key = decodeKey(parts.value(0).toString());
                   ui::DropPosition const position = ui::dropPositionNamed(parts.value(1).toString().toStdString());
                   if (key && accepts && accepts(*key) && onDrop && positions.allows(position)) {
                       onDrop(*key, position);
                   }
               });
}

void ItemBase::showAccessibleName(std::string_view name) const { write("a11yName", toQString(name)); }

namespace {

struct RoleName {
    std::string_view name;
    QAccessible::Role role;
};

// NOLINTBEGIN(modernize-use-designated-initializers): a table of positional pairs, name beside role, reads as one.
constexpr std::array<RoleName, 21> kRoles = {{{"button", QAccessible::Button},
                                              {"chart", QAccessible::Chart},
                                              {"checkbox", QAccessible::CheckBox},
                                              {"dialog", QAccessible::Dialog},
                                              {"document", QAccessible::Document},
                                              {"edit", QAccessible::EditableText},
                                              {"group", QAccessible::Grouping},
                                              {"heading", QAccessible::Heading},
                                              {"link", QAccessible::Link},
                                              {"list", QAccessible::List},
                                              {"listitem", QAccessible::ListItem},
                                              {"menu", QAccessible::PopupMenu},
                                              {"progressbar", QAccessible::ProgressBar},
                                              {"radio", QAccessible::RadioButton},
                                              {"region", QAccessible::Section},
                                              {"slider", QAccessible::Slider},
                                              {"status", QAccessible::StatusBar},
                                              {"tab", QAccessible::PageTab},
                                              {"table", QAccessible::Table},
                                              {"text", QAccessible::StaticText},
                                              {"textbox", QAccessible::EditableText}}};
// NOLINTEND(modernize-use-designated-initializers)

}  // namespace

void ItemBase::showAccessibleRole(std::string_view role) const {
    auto const index = static_cast<std::size_t>(
        std::ranges::distance(kRoles.begin(), std::ranges::find(kRoles, role, &RoleName::name)));
    int value = 0;
    if (index < kRoles.size()) {
        value = static_cast<int>(kRoles.at(index).role);
    }
    write("a11yRole", value);
}

void ItemBase::showTestId(std::string_view testId) const {
    if (_item == nullptr) {
        return;
    }
    QString const identifier = toQString(testId);
    // The root keeps the id, which `findWidget` matches; an input's accessible node is its control, so the control
    // carries the id too, where a driver walking the accessibility tree finds it.
    auto const identify = [&identifier](QQuickItem& target) {
        target.setObjectName(identifier);
        // `Accessible.id` is the automation id a platform driver reads; a Qt without the property resolves no such
        // property, and the objectName alone identifies the item there.
        QQmlProperty const accessibleId{&target, QStringLiteral("Accessible.id"), qmlContext(&target)};
        if (accessibleId.isValid()) {
            static_cast<void>(accessibleId.write(identifier));
        }
    };
    identify(*_item);
    if (auto* const node = qobject_cast<QQuickItem*>(part("accessibleItem")); node != nullptr && node != _item) {
        identify(*node);
    }
    _context->widgets().retag(*this, identifier);
}

void ItemBase::showTooltip(std::string_view text) const { write("tooltip", toQString(text)); }

void ItemBase::showSurface(std::string_view surface) const {
    write("surface", toQString(surface));
    if (auto const* const container = dynamic_cast<ContainerCore const*>(this)) {
        container->passSchemeDown();
    }
}

void ItemBase::takeChords(std::vector<std::string> const& chords, std::function<void(std::string)> onChord) const {
    write("chords", toStringList(chords));
    _relay->answer(QStringLiteral("chord"), [this, chords, onChord = std::move(onChord)](QVariant const& payload) {
        QVariantList const pressed = payload.toList();
        if (pressed.size() != 2 || !reachable()) {
            return false;
        }
        int const key = pressed.at(0).toInt();
        // QFlags' Int is signed in some Qt versions and unsigned in others, so the payload converts to it directly.
        auto const modifiers = Qt::KeyboardModifiers::fromInt(pressed.at(1).value<Qt::KeyboardModifiers::Int>());
        auto const found = std::ranges::find_if(
            chords, [&](std::string const& chord) { return chordMatches(chord, key, modifiers); });
        if (found == chords.end()) {
            return false;
        }
        // Copies: a report below, or the chord's own handler, may destroy this widget and with it this answer.
        std::string const chord = *found;  // NOLINT(performance-unnecessary-copy-initialization)
        auto const handler = onChord;
        QPointer<QQuickItem> const alive{_item.data()};
        if (QQuickItem* const focused =
                _item != nullptr && _item->window() != nullptr ? _item->window()->activeFocusItem() : nullptr) {
            if (ui::detail::isEscapeChord(chord)) {
                giveUpFocusedEdit(focused);
            } else {
                commitFocusedEdit(*_item, focused);
            }
        }
        if (handler && alive) {
            handler(chord);
        }
        return true;
    });
}

void ItemBase::takeHover(std::function<void()> onHover) const {
    write("hoverWatched", static_cast<bool>(onHover));
    _relay->answer(QStringLiteral("hover"), [this, onHover = std::move(onHover)](QVariant const&) {
        if (!onHover || !reachable()) {
            return false;
        }
        onHover();
        return true;
    });
}

QQuickItem* ItemBase::focusTarget() const {
    auto* const target = qobject_cast<QQuickItem*>(part("focusTarget"));
    return target != nullptr ? target : _item.data();
}

void ItemBase::takeFocus() const {
    // A widget the user cannot reach takes no focus: it would take keys a hidden or disabled widget must not.
    // Nor does one behind an open dialog, which is a focus trap while it is open.
    if (!reachable() || _context->behindOverlay(*this)) {
        return;
    }
    if (QQuickItem* const target = focusTarget()) {
        // A scroll around the target brings it into view as it takes the focus, by where it is.
        _context->settler().settleNow();
        target->forceActiveFocus(Qt::OtherFocusReason);
    }
}

bool ItemBase::reachable() const {
    return _item != nullptr && _item->window() != nullptr && _item->isVisible() && _item->isEnabled();
}

ContainerCore::~ContainerCore() {
    for (ItemBase* const child : _children) {
        child->detachedFrom(*this);
    }
}

void ContainerCore::adopt(ItemBase& child) {
    QQuickItem* const content = contentFor(child);
    if (QQuickItem* const item = child.item(); item != nullptr && content != nullptr) {
        item->setParentItem(content);
    }
    // Every MorphUi item declares these; a custom component takes part in the fill and the scheme only if it does.
    CrossFill const fill = crossFill();
    child.offer("fillsWidth", fill.width);
    child.offer("fillsHeight", fill.height);
    child.offer("alignAcross", alignsAcross());
    child.offer("crossAlign", _crossAlign);
    if (QObject* const inherited = scheme()) {
        child.offer("inheritedScheme", QVariant::fromValue(inherited));
    }
    _children.push_back(&child);
    adopted(child);
}

void ContainerCore::alignChildren(ui::Align align) {
    _crossAlign = static_cast<int>(align);
    for (ItemBase const* const child : _children) {
        child->offer("crossAlign", _crossAlign);
    }
}

// NOLINTNEXTLINE(misc-no-recursion): a container's children may be containers, which pass it on in turn.
void ContainerCore::passSchemeDown() const {
    QObject* const inherited = scheme();
    if (inherited == nullptr) {
        return;
    }
    for (ItemBase const* const child : _children) {
        child->offer("inheritedScheme", QVariant::fromValue(inherited));
        auto const* const nested = dynamic_cast<ContainerCore const*>(child);
        if (nested != nullptr && child->read("surface").toString().isEmpty()) {
            nested->passSchemeDown();
        }
    }
}

void ContainerCore::release(ItemBase& child) noexcept {
    auto const found = std::ranges::find(_children, &child);
    if (found == _children.end()) {
        return;
    }
    releasing(child);
    _children.erase(found);
}

namespace {

/// Keeps the focus where it is inside an item while the item changes its parent, which Qt takes the focus from: the
/// field being edited is told not to take that for being left, and then gets the focus, the cursor and the selection
/// back.
class KeptFocus {
public:
    explicit KeptFocus(QQuickItem const& moved) {
        QQuickItem* const focused = moved.window() != nullptr ? moved.window()->activeFocusItem() : nullptr;
        if (focused == nullptr || (focused != &moved && !moved.isAncestorOf(focused))) {
            return;
        }
        _focused = focused;
        _start = focused->property("selectionStart");
        _end = focused->property("selectionEnd");
        _cursor = focused->property("cursorPosition");
        for (QQuickItem* item = focused; item != nullptr && _field == nullptr; item = item->parentItem()) {
            if (QVariant const givenUp = item->property("givenUp"); givenUp.isValid()) {
                _field = item;
                _givenUp = givenUp;
                item->setProperty("givenUp", true);
            }
        }
    }
    KeptFocus(KeptFocus const&) = delete;
    KeptFocus& operator=(KeptFocus const&) = delete;
    KeptFocus(KeptFocus&&) = delete;
    KeptFocus& operator=(KeptFocus&&) = delete;
    ~KeptFocus() {
        if (_focused != nullptr) {
            _focused->forceActiveFocus(Qt::OtherFocusReason);
            restoreCursor();
        }
        if (_field != nullptr) {
            _field->setProperty("givenUp", _givenUp);
        }
    }

private:
    void restoreCursor() const {
        if (!_cursor.isValid()) {
            return;
        }
        int const cursor = _cursor.toInt();
        int const start = _start.toInt();
        int const end = _end.toInt();
        if (!_start.isValid() || start == end) {
            _focused->setProperty("cursorPosition", cursor);
            return;
        }
        // The cursor ends up at the second position, so it stays on its side of the selection.
        QMetaObject::invokeMethod(_focused, "select", Q_ARG(int, cursor == start ? end : start),
                                  Q_ARG(int, cursor == start ? start : end));
    }

    QPointer<QQuickItem> _focused;
    QPointer<QQuickItem> _field;
    QVariant _givenUp;
    QVariant _start;
    QVariant _end;
    QVariant _cursor;
};

}  // namespace

void ContainerCore::take(ItemBase& child, std::size_t index) {
    QQuickItem const* const item = child.item();
    QQuickItem const* const content = contentFor(child);
    // Where the item will not be shown the focus cannot stay, and the field is left as by any other loss of it.
    std::optional<KeptFocus> kept;
    if (item != nullptr && content != nullptr && content->isVisible()) {
        kept.emplace(*item);
    }
    if (ContainerCore* const from = child.container()) {
        from->release(child);
    }
    child.heldBy(*this);
    adopt(child);
    // What is inside the child may have inherited the other container's scheme.
    passSchemeDown();
    move(child, index);
}

void ContainerCore::move(ItemBase& child, std::size_t index) {
    auto const found = std::ranges::find(_children, &child);
    if (found == _children.end()) {
        return;
    }
    auto const origin = static_cast<std::size_t>(std::distance(_children.begin(), found));
    _children.erase(found);
    // `index` counts the children without `child`, as the contract's "the child now at index" does.
    std::size_t const destination = std::min(index, _children.size());
    _children.insert(std::next(_children.begin(), static_cast<std::ptrdiff_t>(destination)), &child);
    if (destination == origin) {
        return;
    }
    reorder(child, origin, destination);
    ++_restacks;
    moved();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a move's two places, in the order moveChild gives them.
void ContainerCore::reorder(ItemBase& child, std::size_t origin, std::size_t destination) {
    static_cast<void>(origin);
    QQuickItem* const item = child.item();
    if (item == nullptr) {
        return;
    }
    if (destination + 1 < _children.size()) {
        if (QQuickItem const* const next = _children.at(destination + 1)->item()) {
            item->stackBefore(next);
        }
    } else if (destination > 0) {
        if (QQuickItem const* const previous = _children.at(destination - 1)->item()) {
            item->stackAfter(previous);
        }
    }
}

}  // namespace morph::qt_quick::detail
