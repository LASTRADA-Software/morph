// SPDX-License-Identifier: Apache-2.0

#include <QMetaMethod>
#include <QMetaObject>
#include <QMetaProperty>
#include <QQuickItem>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>
#include <cctype>
#include <iterator>
#include <string>
#include <utility>

#include "qt_quick/keys.hpp"
#include "qt_quick/kinds.hpp"
#include "qt_quick/settler.hpp"

namespace morph::qt_quick::detail {

// ── Stack, Grid ───────────────────────────────────────────────────────────

StackImpl::StackImpl(Context& context, ui::ContainerWidget* parent, ui::Axis axis)
    : ContainerItemWidget{context, QStringLiteral("MorphStack"), parent,
                          QVariantMap{{QStringLiteral("axis"), axis == ui::Axis::Horizontal ? 1 : 0}}},
      _axis{axis} {
    if (item() != nullptr) {
        context.settler().watch(*item());
    }
}

void StackImpl::setGap(int gap) { write("gap", gap); }

void StackImpl::setAlign(ui::Align align) {
    write("align", static_cast<int>(align));
    alignChildren(align);
}

void StackImpl::setJustify(ui::Justify justify) { write("justify", static_cast<int>(justify)); }

void StackImpl::setWrap(bool wrap) {
    _wrap = wrap;
    write("wrap", wrap);
}

void StackImpl::setDivided(bool divided) { write("divided", divided); }

void StackImpl::setSelected(bool selected) {
    write("selectable", true);
    write("selected", selected);
}

void StackImpl::setPassesBleed(bool passes) { write("passesBleed", passes); }

void StackImpl::setActionRow() { write("actionRow", true); }

void StackImpl::setHeadBar(bool headBar) { write("headBar", headBar); }

void StackImpl::setPadding(ui::Padding padding) {
    write("paddingV", padding.vertical);
    write("paddingH", padding.horizontal);
}

namespace {

// Has the container place its children again, with the next settle, whenever a cell's implicit size or visibility
// changes. The container's item is the connection's context, and the call goes through it, not through the widget,
// which may be gone while Qt still holds the item. Never at once: `place` writes the cell's width, and a cell whose
// implicit size follows from its own width (a wrapped text) is mid-way through updating bindings on that width when it
// reports the change, so a direct write re-enters those bindings, which Qt then leaves at their stale values.
void placeOnChange(QQuickItem* container, QQuickItem const* cell) {
    auto const settle = [container] { QMetaObject::invokeMethod(container, "settleLater", Qt::DirectConnection); };
    QObject::connect(cell, &QQuickItem::implicitWidthChanged, container, settle);
    QObject::connect(cell, &QQuickItem::implicitHeightChanged, container, settle);
    QObject::connect(cell, &QQuickItem::visibleChanged, container, settle);
}

}  // namespace

void StackImpl::adopted(ItemBase& child) {
    child.offer("listAxis", _axis == ui::Axis::Horizontal ? 1 : 0);
    QQuickItem const* const cell = child.item();
    if (_wrap && cell != nullptr && item() != nullptr) {
        placeOnChange(item(), cell);
    }
}

GridImpl::GridImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphGrid"), parent} {
    if (item() != nullptr) {
        context.settler().watch(*item());
    }
}

void GridImpl::setColumns(int columns) { write("columns", std::max(1, columns)); }

void GridImpl::setTracks(std::vector<ui::GridTrack> const& tracks) {
    QVariantList list;
    for (ui::GridTrack const& track : tracks) {
        list.append(QVariantMap{{QStringLiteral("kind"), static_cast<int>(track.width.kind)},
                                {QStringLiteral("amount"), track.width.amount},
                                {QStringLiteral("align"), static_cast<int>(track.align)}});
    }
    write("tracks", list);
}

void GridImpl::setMinColumnWidth(int units) { write("minColumnWidth", units); }

void GridImpl::adopted(ItemBase& child) {
    QQuickItem const* const cell = child.item();
    if (cell == nullptr || item() == nullptr) {
        return;
    }
    placeOnChange(item(), cell);
    // The sizes a cell requests arrive after it is adopted, and each one changes where the grid puts it.
    QMetaObject const* const cellType = cell->metaObject();
    QMetaObject const* const gridType = item()->metaObject();
    int const settle = gridType->indexOfMethod("settleLater()");
    if (settle < 0) {
        return;
    }
    for (char const* const name : {"widthKind", "widthAmount", "heightKind", "heightAmount", "minWidthUnits",
                                   "maxWidthUnits", "minHeightUnits", "maxHeightUnits", "alignSelf"}) {
        QMetaProperty const property = cellType->property(cellType->indexOfProperty(name));
        if (property.isValid() && property.hasNotifySignal()) {
            QObject::connect(cell, property.notifySignal(), item(), gridType->method(settle));
        }
    }
}

void GridImpl::setGap(int gap) { write("gap", gap); }

void GridImpl::setAlign(ui::Align align) {
    write("align", static_cast<int>(align));
    alignChildren(align);
}

void GridImpl::setSpan(ui::Widget& child, int span) {
    if (ItemBase const* const base = baseOf(child)) {
        base->write("columnSpan", std::max(1, span));
        call("settleLater");
    }
}

// ── Popover ───────────────────────────────────────────────────────────────

PopoverImpl::PopoverImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphPopover"), parent} {}

void PopoverImpl::setOpen(bool open) {
    if (read("shown").toBool() != open) {
        call("show", open);
    }
}

void PopoverImpl::setWidth(int units) { write("widthUnits", units); }

void PopoverImpl::setOnDismiss(ui::Action onDismiss) {
    relay().on(QStringLiteral("dismiss"), [onDismiss = std::move(onDismiss)](QVariant const&) {
        if (onDismiss) {
            onDismiss();
        }
    });
}

// ── Panel, Scroll, Slot ───────────────────────────────────────────────────

PanelImpl::PanelImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphPanel"), parent} {}

QObject* PanelImpl::scheme() const {
    return read("surface").toString().isEmpty() ? context().themeObject("cardScheme") : part("scheme");
}

void PanelImpl::setTitle(std::string_view title) { write("title", toQString(title)); }

void PanelImpl::setHeader(ui::Widget& header) {
    ItemBase const* const base = baseOf(header);
    auto* const area = qobject_cast<QQuickItem*>(part("headerArea"));
    if (base != nullptr && base->item() != nullptr && area != nullptr) {
        base->item()->setParentItem(area);
    }
}

void PanelImpl::setPadding(int padding) { write("padding", padding); }

void PanelImpl::setCollapsible(bool collapsible) { write("collapsible", collapsible); }

void PanelImpl::setCollapsed(bool collapsed) { write("collapsed", collapsed); }

void PanelImpl::setOnToggle(std::function<void(bool)> onToggle) {
    relay().on(QStringLiteral("toggle"), [onToggle = std::move(onToggle)](QVariant const& payload) {
        if (onToggle) {
            onToggle(payload.toBool());
        }
    });
}

ScrollImpl::ScrollImpl(Context& context, ui::ContainerWidget* parent, ui::Axis axis)
    : ContainerItemWidget{context, QStringLiteral("MorphScroll"), parent,
                          QVariantMap{{QStringLiteral("axis"), axis == ui::Axis::Horizontal ? 1 : 0},
                                      {QStringLiteral("bar"),
                                       QVariant::fromValue(&context.component(QStringLiteral("MorphScrollBar")))}}} {
    // A horizontal scroll's content is a row stack of its own, which no widget stands for.
    if (QObject* const body = part("body"); axis == ui::Axis::Horizontal && body != nullptr) {
        context.settler().watch(*body);
    }
}

SlotImpl::SlotImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphSlot"), parent,
                          QVariantMap{{QStringLiteral("bar"),
                                       QVariant::fromValue(&context.component(QStringLiteral("MorphScrollBar")))}}} {}

// ── Tabs ──────────────────────────────────────────────────────────────────

TabsImpl::TabsImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphTabs"), parent} {}

void TabsImpl::setTabs(std::vector<std::string> const& labels) { write("labels", toStringList(labels)); }

void TabsImpl::setSelected(std::size_t index) {
    int const count = static_cast<int>(read("labels").toStringList().size());
    int const wanted = std::cmp_less(index, count) ? static_cast<int>(index) : -1;
    if (highlighted() != wanted) {
        call("select", wanted);
    }
}

void TabsImpl::setOnSelect(std::function<void(std::size_t)> onSelect) {
    relay().on(QStringLiteral("select"), [onSelect = std::move(onSelect)](QVariant const& payload) {
        int const index = payload.toInt();
        if (index >= 0 && onSelect) {
            onSelect(static_cast<std::size_t>(index));
        }
    });
}

void TabsImpl::setBarShown(bool shown) { write("barShown", shown); }

void TabsImpl::setMoreLabel(std::string_view label) { write("moreLabel", toQString(label)); }

void TabsImpl::setInset(int inset) { write("inset", inset); }

void TabsImpl::setPageInset(int inset) { write("pageInset", inset); }

void TabsImpl::setStripSurface(std::string_view surface) { write("stripSurface", toQString(surface)); }

void SlotImpl::setScrollable(bool scrollable) { write("scrollable", scrollable); }

int TabsImpl::highlighted() const { return read("highlighted").toInt(); }

std::string TabsImpl::shownText() const {
    QStringList const labels = read("labels").toStringList();
    int const index = highlighted();
    return index >= 0 && index < labels.size() ? toUtf8(labels.at(index)) : std::string{};
}

// ── Splitter ──────────────────────────────────────────────────────────────

SplitterImpl::SplitterImpl(Context& context, ui::ContainerWidget* parent, ui::Axis axis)
    : ContainerItemWidget{
          context, QStringLiteral("MorphSplitter"), parent,
          QVariantMap{{QStringLiteral("axis"), axis == ui::Axis::Horizontal ? 1 : 0},
                      {QStringLiteral("handle"),
                       QVariant::fromValue(&context.component(QStringLiteral("MorphSplitterHandle")))}}} {}

void SplitterImpl::setSizes(std::vector<int> const& sizes) {
    QVariantList list;
    for (int const size : sizes) {
        list.append(size);
    }
    write("sizes", list);
    call("apply");
}

void SplitterImpl::setOnResize(std::function<void(std::vector<int>)> onResize) {
    relay().on(QStringLiteral("resize"), [onResize = std::move(onResize)](QVariant const& payload) {
        QVariantList const given = payload.toList();
        std::vector<int> sizes;
        sizes.reserve(static_cast<std::size_t>(given.size()));
        for (QVariant const& size : given) {
            sizes.push_back(size.toInt());
        }
        if (onResize) {
            onResize(std::move(sizes));
        }
    });
}

QQuickItem* SplitterImpl::contentFor(ItemBase& child) {
    static_cast<void>(child);
    // A split view takes its panes through its container API, in `adopted`.
    return nullptr;
}

void SplitterImpl::adopted(ItemBase& child) {
    QObject* const split = part("content");
    if (split != nullptr && child.item() != nullptr) {
        QMetaObject::invokeMethod(split, "addItem", Q_ARG(QQuickItem*, child.item()));
        call("apply");
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a move's two places, in the order moveChild gives them.
void SplitterImpl::reorder(ItemBase& child, std::size_t origin, std::size_t destination) {
    static_cast<void>(child);
    if (QObject* const split = part("content")) {
        QMetaObject::invokeMethod(split, "moveItem", Q_ARG(int, static_cast<int>(origin)),
                                  Q_ARG(int, static_cast<int>(destination)));
    }
}

void SplitterImpl::releasing(ItemBase& child) noexcept {
    QObject* const split = part("content");
    auto const found = std::ranges::find(children(), &child);
    if (split == nullptr || found == children().end()) {
        return;
    }
    QQuickItem* taken = nullptr;
    QMetaObject::invokeMethod(split, "takeItem", Q_RETURN_ARG(QQuickItem*, taken),
                              Q_ARG(int, static_cast<int>(std::distance(children().begin(), found))));
}

// ── Collapsible ───────────────────────────────────────────────────────────

CollapsibleImpl::CollapsibleImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphCollapsible"), parent} {}

void CollapsibleImpl::setTitle(std::string_view title) { write("title", toQString(title)); }

void CollapsibleImpl::setHeader(ui::Widget& header) {
    ItemBase const* const base = baseOf(header);
    auto* const area = qobject_cast<QQuickItem*>(part("headerArea"));
    if (base != nullptr && base->item() != nullptr && area != nullptr) {
        base->item()->setParentItem(area);
    }
}

void CollapsibleImpl::setOpen(bool open) { write("open", open); }

void CollapsibleImpl::setOnToggle(std::function<void(bool)> onToggle) {
    relay().on(QStringLiteral("toggle"), [onToggle = std::move(onToggle)](QVariant const& payload) {
        if (onToggle) {
            onToggle(payload.toBool());
        }
    });
}

void CollapsibleImpl::toggleByUser() const {
    if (!reachable()) {
        return;
    }
    if (QObject* const toggle = item() != nullptr ? item()->findChild<QObject*>(QStringLiteral("toggle")) : nullptr) {
        QMetaObject::invokeMethod(toggle, "clicked");
    }
}

// ── Tree ──────────────────────────────────────────────────────────────────

namespace {

std::optional<ui::TreeKey> treeKeyNamed(QString const& name) {
    struct Named {
        char const* name;
        ui::TreeKey key;
    };
    static constexpr auto kNames = std::to_array<Named>({
        {.name = "up", .key = ui::TreeKey::Up},
        {.name = "down", .key = ui::TreeKey::Down},
        {.name = "left", .key = ui::TreeKey::Left},
        {.name = "right", .key = ui::TreeKey::Right},
        {.name = "home", .key = ui::TreeKey::Home},
        {.name = "end", .key = ui::TreeKey::End},
        {.name = "openSiblings", .key = ui::TreeKey::OpenSiblings},
        {.name = "enter", .key = ui::TreeKey::Enter},
        {.name = "moveUp", .key = ui::TreeKey::MoveUp},
        {.name = "moveDown", .key = ui::TreeKey::MoveDown},
        {.name = "moveIn", .key = ui::TreeKey::MoveIn},
        {.name = "moveOut", .key = ui::TreeKey::MoveOut},
    });
    for (Named const& entry : kNames) {
        if (name == QLatin1String(entry.name)) {
            return entry.key;
        }
    }
    return std::nullopt;
}

}  // namespace

TreeImpl::TreeImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphTree"), parent} {
    relay().on(QStringLiteral("key"), [this](QVariant const& payload) {
        auto const named = treeKeyNamed(payload.toString());
        auto const index = _focused ? ui::treeIndexOf(_rows, *_focused) : std::nullopt;
        if (named && index) {
            apply(ui::treeStep(_rows, *index, *named, _movable));
        }
    });
    // A press on a row: its index and whether it was on the disclosure mark.
    relay().on(QStringLiteral("press"), [this](QVariant const& payload) {
        QVariantList const parts = payload.toList();
        auto const index = static_cast<std::size_t>(parts.value(0).toInt());
        if (index >= _rows.size()) {
            return;
        }
        ui::TreeRow const& row = _rows.at(index);
        ui::TreeStep step;
        step.focus = index;
        if (parts.value(1).toBool() && row.hasChildren) {
            step.toggles.push_back({.key = row.key, .open = !row.expanded});
        } else {
            step.select = row.key;
        }
        apply(step);
    });
}

void TreeImpl::adopted(ItemBase& child) {
    static_cast<void>(child);
    showDepths();
}

void TreeImpl::moved() { showDepths(); }

void TreeImpl::releasing(ItemBase& child) noexcept { showDepths(&child); }

void TreeImpl::showDepths(ItemBase const* leaving) {
    std::size_t place = 0;
    for (ItemBase const* const child : children()) {
        if (child == leaving) {
            continue;
        }
        child->offer("treeDepth", place < _rows.size() ? _rows.at(place).depth : 0);
        ++place;
    }
    // The row marks find their child by its place, so they look again whenever the places change.
    write("revision", static_cast<qlonglong>(++_revision));
}

void TreeImpl::showIndexes() const {
    auto const index = [this](std::optional<ui::Key> const& key) {
        auto const found = key ? ui::treeIndexOf(_rows, *key) : std::nullopt;
        return found ? static_cast<int>(*found) : -1;
    };
    write("selectedIndex", index(_selected));
    write("focusedIndex", index(_focused));
}

void TreeImpl::setRows(std::vector<ui::TreeRow> const& rows) {
    // The focus stays on its row while the rows change, and goes to the nearest row above it that is still shown when
    // its row is gone.
    _focused = ui::treeFocusAfter(_rows, rows, _focused);
    _rows = rows;
    QVariantList list;
    for (ui::TreeRow const& row : _rows) {
        list.append(QVariantMap{
            {QStringLiteral("depth"), row.depth},
            {QStringLiteral("hasChildren"), row.hasChildren},
            {QStringLiteral("expanded"), row.expanded},
        });
    }
    write("rows", list);
    showDepths();
    showIndexes();
}

void TreeImpl::setSelected(std::optional<ui::Key> const& key) {
    _selected = key;
    showIndexes();
}

void TreeImpl::setLabel(std::string_view label) { write("label", toQString(label)); }

void TreeImpl::apply(ui::TreeStep const& step) {
    if (step.focus && *step.focus < _rows.size()) {
        _focused = _rows.at(*step.focus).key;
        showIndexes();
    }
    auto const onToggle = _onToggle;
    auto const onSelect = _onSelect;
    auto const onMove = _onMove;
    for (ui::TreeToggle const& toggle : step.toggles) {
        if (onToggle) {
            onToggle(toggle.key, toggle.open);
        }
    }
    if (step.select && onSelect) {
        onSelect(*step.select);
    }
    if (step.move && onMove && ui::treeMoveAllowed(_rows, step.move->key, step.move->target)) {
        onMove(step.move->key, step.move->target, step.move->position);
    }
}

// ── DropZone ──────────────────────────────────────────────────────────────

DropZoneImpl::DropZoneImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphDropZone"), parent} {
    relay().answer(QStringLiteral("takes"), [this](QVariant const& payload) {
        QVariantList const urls = payload.toList();
        std::vector<std::string> paths;
        paths.reserve(static_cast<std::size_t>(urls.size()));
        for (QVariant const& url : urls) {
            paths.push_back(localPath(url.toString()));
        }
        return takes(paths);
    });
}

void DropZoneImpl::setAccept(std::vector<std::string> const& extensions) { _accept = extensions; }

void DropZoneImpl::setMultiple(bool multiple) { _multiple = multiple; }

void DropZoneImpl::setOnDrop(std::function<void(std::vector<std::string>)> onDrop) {
    relay().on(QStringLiteral("files"), [onDrop = std::move(onDrop)](QVariant const& payload) {
        QVariantList const urls = payload.toList();
        std::vector<std::string> paths;
        paths.reserve(static_cast<std::size_t>(urls.size()));
        for (QVariant const& url : urls) {
            paths.push_back(localPath(url.toString()));
        }
        if (onDrop) {
            onDrop(std::move(paths));
        }
    });
}

namespace {

std::string lowered(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char chr) { return static_cast<char>(std::tolower(chr)); });
    return out;
}

}  // namespace

bool DropZoneImpl::takes(std::vector<std::string> const& paths) const {
    if (paths.empty() || (!_multiple && paths.size() > 1)) {
        return false;
    }
    if (_accept.empty()) {
        return true;
    }
    return std::ranges::all_of(paths, [this](std::string const& path) {
        std::string const name = lowered(path);
        return std::ranges::any_of(_accept, [&name](std::string const& extension) {
            std::string const wanted = lowered(extension);
            return name.size() >= wanted.size() && name.ends_with(wanted);
        });
    });
}

bool DropZoneImpl::offer(std::vector<std::string> const& paths) const {
    if (!reachable()) {
        return false;
    }
    QVariantList urls;
    for (std::string const& path : paths) {
        urls.append(QUrl::fromLocalFile(toQString(path)));
    }
    return askBool("offer", QVariant{urls});
}

}  // namespace morph::qt_quick::detail
