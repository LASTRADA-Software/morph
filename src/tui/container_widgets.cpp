// SPDX-License-Identifier: Apache-2.0

#include "tui/container_widgets.hpp"

#include <algorithm>
#include <core/tui/Box.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/Theme.hpp>
#include <cstdint>
#include <iterator>
#include <memory>
#include <morph/ui/tree.hpp>
#include <numeric>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "tui/drag.hpp"

namespace morph::tui::detail {

void StackImpl::setGap(int gap) {
    _gapStep = gap;
    _gap = layout::stepCells(gap, _axis);
    refresh();
}

void StackImpl::setPadding(ui::Padding padding) {
    _paddingRows = layout::stepCells(padding.vertical, ui::Axis::Vertical);
    _paddingColumns = layout::stepCells(padding.horizontal, ui::Axis::Horizontal);
    refresh();
}

void StackImpl::setPassesBleed(bool passes) { assign(_passesBleed, passes); }

void StackImpl::setSelected(bool selected) {
    _selectable = true;
    _selected = selected;
    refresh();
}

void StackImpl::setWrap(bool wrap) { assign(_wrap, wrap); }

StackImpl::WrappedLines StackImpl::wrappedLines(int width) const {
    WrappedLines lines;
    std::vector<layout::Item> items;
    for (WidgetBase const* const child : children()) {
        if (!child->shown()) {
            continue;
        }
        ui::LayoutHints const& hints = child->layout();
        layout::Bounds bounds = layout::boundsOf(hints.minWidth, hints.maxWidth);
        bounds.minimum = std::max(bounds.minimum, child->contentMinimumWidth());
        lines.shown.push_back(child);
        items.push_back(layout::Item{.sizing = hints.width,
                                     .natural = child->naturalSize().width,
                                     .minimum = bounds.minimum,
                                     .maximum = bounds.maximum});
    }
    lines.plan = layout::planWrap(items, layout::Track{.length = width, .gap = _gap}, _justify);
    lines.lineHeights.assign(static_cast<std::size_t>(lines.plan.lines), 0);
    for (auto const [child, placed] : std::views::zip(lines.shown, lines.plan.placed)) {
        int& height = lines.lineHeights.at(static_cast<std::size_t>(placed.line));
        height = std::max(height, requestedSize(*child).height);
    }
    return lines;
}

void StackImpl::setAlign(ui::Align align) { assign(_align, align); }

void StackImpl::setJustify(ui::Justify justify) { assign(_justify, justify); }

void StackImpl::setColumnLayout(std::vector<int> extents, int gap, std::vector<CellPlace> places) {
    // The table sets this as it draws, every frame, so only another layout drops the kept measures.
    if (extents != _extents || gap != _extentGap) {
        context().sizesChanged();
    }
    _extents = std::move(extents);
    _extentGap = gap;
    _places = std::move(places);
}

void StackImpl::setCellSlots(std::vector<CellSlot> slots) {
    if (slots != _slots) {
        context().sizesChanged();
    }
    _slots = std::move(slots);
}

// NOLINTNEXTLINE(misc-no-recursion): as `StackImpl::leastHeight`
int leastColumnHeight(std::span<WidgetBase* const> children, int gap) {
    int total = 0;
    int count = 0;
    for (WidgetBase* const& child : children) {
        if (!child->shown()) {
            continue;
        }
        ++count;
        if (child->layout().height.kind == ui::Sizing::Kind::Stretch) {
            auto const* const stack = dynamic_cast<StackImpl const*>(child);
            total += child->layout().minHeight.value_or(stack != nullptr ? stack->leastHeight() : 0);
        } else {
            total += stackNaturalSize(std::span{&child, 1}, ui::Axis::Vertical, 0).height;
        }
    }
    return total + (std::max(0, count - 1) * gap);
}

// NOLINTNEXTLINE(misc-no-recursion): a stack of stacks, as deep as the view nests
int StackImpl::leastHeight() const {
    return _axis == ui::Axis::Vertical && _slots.empty() ? leastColumnHeight(children(), _gap) + (2 * _paddingRows)
                                                         : 0;
}

::core::tui::Size StackImpl::measureNatural() const {
    auto const inner = innerNaturalSize();
    return {.width = inner.width + leadingColumns() + _paddingColumns, .height = inner.height + (2 * _paddingRows)};
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): sums the children's natural sizes along the axis and takes the maximum across it, with the gap and fill rules in one pass
::core::tui::Size StackImpl::innerNaturalSize() const {
    if (!_slots.empty()) {
        int width = 0;
        int height = 0;
        for (auto const [child, slot] : std::views::zip(children(), _slots)) {
            if (child->shown() && slot.width > 0) {
                width = std::max(width, slot.x + slot.width);
                height = std::max(height, requestedSize(*child).height);
            }
        }
        return {.width = width, .height = height};
    }
    if (_wrap && _axis == ui::Axis::Horizontal && _extents.empty()) {
        // One line is the natural width; the height is that of the lines at the width the row was last drawn at.
        // A child with no width takes no gap, as `planWrap` places it, so a shown but empty child does not widen the
        // row.
        int total = 0;
        int tallest = 0;
        int sharing = 0;
        for (WidgetBase const* const child : children()) {
            if (!child->shown()) {
                continue;
            }
            ::core::tui::Size const natural = requestedSize(*child);
            total += natural.width;
            tallest = std::max(tallest, natural.height);
            sharing += natural.width > 0 ? 1 : 0;
        }
        total += sharing > 1 ? _gap * (sharing - 1) : 0;
        ::core::tui::Size const oneLine{.width = total, .height = tallest};
        if (_drawnWidth <= 0) {
            return oneLine;
        }
        WrappedLines const lines = wrappedLines(_drawnWidth);
        int const rowGap = layout::stepCells(_gapStep, ui::Axis::Vertical);
        int height = 0;
        for (int const lineHeight : lines.lineHeights) {
            height += lineHeight;
        }
        if (!lines.lineHeights.empty()) {
            height += rowGap * (static_cast<int>(lines.lineHeights.size()) - 1);
        }
        return ::core::tui::Size{.width = oneLine.width, .height = std::max(height, oneLine.height)};
    }
    if (_extents.empty()) {
        return stackNaturalSize(children(), _axis, _gap);
    }
    // A lifted cell is a table's to size: it does not make its row taller.
    std::vector<WidgetBase*> own;
    std::ranges::copy_if(children(), std::back_inserter(own),
                         [](WidgetBase const* child) { return !child->lifted(); });
    auto const natural = stackNaturalSize(own, _axis, 0);
    int const columns =
        std::accumulate(_extents.begin(), _extents.end(), 0) + (_extentGap * (static_cast<int>(_extents.size()) - 1));
    return _axis == ui::Axis::Horizontal ? ::core::tui::Size{.width = columns, .height = natural.height}
                                         : ::core::tui::Size{.width = natural.width, .height = columns};
}

int StackImpl::measureContentMinimum() const {
    if (!_extents.empty() || !_slots.empty()) {
        return 0;
    }
    bool const along = _axis == ui::Axis::Horizontal && !_wrap;
    int content = 0;
    int count = 0;
    for (WidgetBase const* const child : children()) {
        if (child->shown()) {
            int const minimum = child->contentMinimumWidth();
            content = along ? content + minimum : std::max(content, minimum);
            ++count;
        }
    }
    if (content == 0) {
        return 0;
    }
    return content + (along ? _gap * (count - 1) : 0) + leadingColumns() + _paddingColumns;
}

std::vector<::core::tui::Rect> StackImpl::childAreas(::core::tui::Size size) const {
    // A holder lies over its container's whole span, so it pads its children by the container's padding itself.
    int const passed = _passesBleed && container() != nullptr ? container()->bleedColumns() : 0;
    auto const inside = layout::pad({.x = 0, .y = 0, .width = size.width, .height = size.height}, _paddingRows,
                                    _paddingColumns + passed);
    // The selection's column, when the padding has none, comes off the leading side only.
    int const extra = leadingColumns() - _paddingColumns;
    auto areas = innerAreas({.width = std::max(inside.width - extra, 0), .height = inside.height});
    for (auto& area : areas) {
        area.x += inside.x + extra;
        area.y += inside.y;
    }
    if (_axis == ui::Axis::Vertical) {
        bleedAreas(children(), areas, {.x = 0, .y = 0, .width = size.width, .height = size.height});
    }
    return areas;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): assigns each child its area along the axis in one pass; the stretch weights and leftover cells depend on the running offset
std::vector<::core::tui::Rect> StackImpl::innerAreas(::core::tui::Size size) const {
    if (!_slots.empty()) {
        std::vector<::core::tui::Rect> areas(children().size());
        for (auto const [child, slot, area] : std::views::zip(children(), _slots, areas)) {
            if (!child->shown() || slot.width <= 0) {
                continue;
            }
            int const height = slot.place.down == ui::Align::Stretch
                                   ? size.height
                                   : std::min(requestedSize(*child).height, size.height);
            area = {.x = slot.x,
                    .y = alignedOffset(slot.place.down, height, size.height),
                    .width = slot.width,
                    .height = height};
            // A cell placed at its natural width sits where its column asks; a wider one fills the column.
            if (child->placedAcrossColumn() &&
                (slot.place.across == ui::Align::Center || slot.place.across == ui::Align::End)) {
                int const natural = std::min(requestedSize(*child).width, slot.width);
                area.x += alignedOffset(slot.place.across, natural, slot.width);
                area.width = natural;
            }
        }
        return areas;
    }
    if (_wrap && _axis == ui::Axis::Horizontal && _extents.empty()) {
        WrappedLines const lines = wrappedLines(size.width);
        int const rowGap = layout::stepCells(_gapStep, ui::Axis::Vertical);
        std::vector<int> lineY;
        int y = 0;
        for (int const lineHeight : lines.lineHeights) {
            lineY.push_back(y);
            y += lineHeight + rowGap;
        }
        std::vector<::core::tui::Rect> areas(children().size());
        std::size_t shownIndex = 0;
        for (auto const [child, area] : std::views::zip(children(), areas)) {
            if (!child->shown()) {
                continue;
            }
            layout::WrapPlaced const& placed = lines.plan.placed.at(shownIndex++);
            auto const line = static_cast<std::size_t>(placed.line);
            int const lineHeight = lines.lineHeights.at(line);
            ui::LayoutHints const& hints = child->layout();
            ui::Align const across = hints.alignSelf.value_or(_align);
            int const height = alignedExtent(across, hints.height, requestedSize(*child).height, lineHeight,
                                             layout::boundsOf(hints.minHeight, hints.maxHeight));
            area = {.x = placed.x,
                    .y = lineY.at(line) + alignedOffset(across, height, lineHeight),
                    .width = placed.width,
                    .height = height};
        }
        return areas;
    }
    return stackAreas(children(), {.x = 0, .y = 0, .width = size.width, .height = size.height},
                      StackSpec{.axis = _axis,
                                .gap = _extents.empty() ? _gap : _extentGap,
                                .extents = _extents,
                                .places = _places,
                                // A table row's cells are placed by their columns, whatever the row's own
                                // alignment: a cell takes none.
                                .align = _extents.empty() ? _align : ui::Align::Center,
                                .justify = _justify});
}

void StackImpl::paint(::core::tui::Canvas& canvas) {
    int const innerWidth = std::max(canvas.size().width - leadingColumns() - _paddingColumns, 0);
    if (_wrap && innerWidth != _drawnWidth) {
        // The row's height follows its width, so its container lays it out again at the next frame.
        _drawnWidth = innerWidth;
        refresh();
    }
    placeChildren(childAreas(canvas.size()));
    if (_selected) {
        for (int row = 0; row < canvas.size().height; ++row) {
            canvas.putString(row, 0, "▌", canvas.theme().listItemSelected);
        }
    }
}

::core::tui::Size ScrollImpl::measureNatural() const { return stackNaturalSize(children(), _scroller.axis(), 0); }

std::vector<::core::tui::Rect> ScrollImpl::childAreas(::core::tui::Size size) const {
    return _scroller.childAreas(*this, size);
}

bool ScrollImpl::wantsFocus() const { return ScrollViewport::wantsFocus(*this); }

void ScrollImpl::paint(::core::tui::Canvas& canvas) { _scroller.paint(*this, canvas); }

::core::tui::EventResult ScrollImpl::key(::core::tui::KeyEvent const& key) { return _scroller.key(*this, key); }

bool ScrollImpl::wheel(int delta) { return _scroller.wheel(*this, delta); }

void PopoverImpl::setOpen(bool open) { applyVisible(open); }

::core::tui::Size PopoverImpl::measureNatural() const { return stackNaturalSize(children(), ui::Axis::Vertical, 0); }

std::vector<::core::tui::Rect> PopoverImpl::childAreas(::core::tui::Size size) const {
    return stackAreas(children(), {.x = 0, .y = 0, .width = size.width, .height = size.height},
                      StackSpec{.axis = ui::Axis::Vertical});
}

void PopoverImpl::paint(::core::tui::Canvas& canvas) { placeChildren(childAreas(canvas.size())); }

::core::tui::Size SlotImpl::measureNatural() const { return stackNaturalSize(children(), ui::Axis::Vertical, 0); }

::core::tui::Size SlotImpl::contentInsets() const {
    return container() != nullptr ? container()->pageInsets() : ::core::tui::Size{};
}

std::vector<::core::tui::Rect> SlotImpl::childAreas(::core::tui::Size size) const {
    if (scrolls(size.height)) {
        return _scroller.childAreas(*this, size);
    }
    auto const inset = contentInsets();
    auto areas = stackAreas(children(),
                            {.x = inset.width,
                             .y = inset.height,
                             .width = std::max(0, size.width - (2 * inset.width)),
                             .height = std::max(0, size.height - (2 * inset.height))},
                            StackSpec{.axis = ui::Axis::Vertical});
    bleedAreas(children(), areas, {.x = 0, .y = 0, .width = size.width, .height = 0});
    return areas;
}

// A slot not laid out yet has no height to be too low by: it takes the focus once a frame finds it scrolls.
bool SlotImpl::wantsFocus() const { return height() > 0 && scrolls(height()) && ScrollViewport::wantsFocus(*this); }

void SlotImpl::paint(::core::tui::Canvas& canvas) {
    if (scrolls(canvas.size().height)) {
        _scroller.paint(*this, canvas);
        return;
    }
    placeChildren(childAreas(canvas.size()));
}

::core::tui::EventResult SlotImpl::key(::core::tui::KeyEvent const& key) {
    return scrolls(height()) ? _scroller.key(*this, key) : ::core::tui::EventResult::Ignored;
}

bool SlotImpl::wheel(int delta) { return scrolls(height()) && _scroller.wheel(*this, delta); }

std::optional<int> SlotImpl::revealRow(WidgetBase const& inner, int row) {
    return scrolls(height()) ? _scroller.revealRow(*this, inner, row) : std::nullopt;
}

void SlotImpl::setScrollable(bool scrollable) {
    if (scrollable != _scrollable) {
        _scrollable = scrollable;
        refresh();
    }
}

int SlotImpl::height() const { return view().area().height; }

// The slot scrolls once its content needs more rows than it has: a child that stretches down needs its `minHeight`,
// or, without one, what its own content needs at least, and any other child its natural height.
bool SlotImpl::scrolls(int height) const {
    if (!_scrollable) {
        return false;
    }
    int const padding = 2 * contentInsets().height;
    return leastColumnHeight(children(), 0) + padding > height;
}

void GridImpl::setColumns(int columns) { assign(_columns, columns); }

void GridImpl::setTracks(std::vector<ui::GridTrack> const& tracks) { assign(_tracks, tracks); }

void GridImpl::setMinColumnWidth(int units) { assign(_minColumnWidth, units); }

void GridImpl::setGap(int gap) {
    _columnGap = layout::stepCells(gap, ui::Axis::Horizontal);
    _rowGap = layout::stepCells(gap, ui::Axis::Vertical);
    refresh();
}

void GridImpl::setAlign(ui::Align align) { assign(_align, align); }

void GridImpl::setSpan(ui::Widget& child, int span) {
    auto& cell = WidgetBase::of(child);
    if (cell.container() != this) {
        throw std::logic_error{"morph::tui: setSpan of a widget that is not this grid's child"};
    }
    _spans.insert_or_assign(&cell, span);
    refresh();
}

void GridImpl::childForgotten(WidgetBase& child) { _spans.erase(&child); }

int GridImpl::spanOf(WidgetBase const* child) const {
    auto const found = _spans.find(child);
    return found == _spans.end() ? 1 : found->second;
}

std::vector<layout::GridCell> GridImpl::cellsOf(std::span<WidgetBase* const> shown) const {
    std::vector<layout::GridCell> cells;
    cells.reserve(shown.size());
    for (auto const* child : shown) {
        cells.push_back(
            layout::GridCell{.span = spanOf(child),
                             .naturalHeight = child->naturalSize().height,
                             .height = child->layout().height,
                             .bounds = layout::boundsOf(child->layout().minHeight, child->layout().maxHeight)});
    }
    return cells;
}

std::vector<layout::Item> GridImpl::trackItems(std::span<WidgetBase* const> shown) const {
    std::vector<layout::Item> items;
    items.reserve(_tracks.size());
    for (ui::GridTrack const& track : _tracks) {
        items.push_back(layout::Item{.sizing = track.width, .natural = 0});
    }
    // Where each cell lands depends only on the spans, so a plan of no width says which track each one is in.
    auto const slots = layout::planGrid(items, cellsOf(shown), layout::Track{}, 0).slots;
    for (auto const [child, slot] : std::views::zip(shown, slots)) {
        if (slot.span == 1) {
            auto& item = items.at(static_cast<std::size_t>(slot.column));
            item.natural = std::max(item.natural, requestedSize(*child).width);
        }
    }
    return items;
}

int GridImpl::shownColumns(int width) const {
    int const columns = std::max(1, _columns);
    if (_minColumnWidth <= 0 || !_tracks.empty()) {
        return columns;
    }
    // n columns need n * minimum + (n - 1) * gap cells: n <= (width + gap) / (minimum + gap).
    return std::clamp((width + _columnGap) / (_minColumnWidth + _columnGap), 1, columns);
}

layout::GridPlan GridImpl::planOf(std::span<WidgetBase* const> shown, int width) const {
    layout::Track const track{.length = width, .gap = _columnGap};
    return _tracks.empty() ? layout::planGrid(shownColumns(width), cellsOf(shown), track, _rowGap)
                           : layout::planGrid(trackItems(shown), cellsOf(shown), track, _rowGap);
}

::core::tui::Size GridImpl::measureNatural() const {
    auto const shown = shownChildren();
    if (shown.empty()) {
        return {.width = 0, .height = 0};
    }
    if (!_tracks.empty()) {
        // Each track at its natural width: a fixed one its amount, a content or stretch one its widest cell.
        auto const items = trackItems(shown);
        int width = _columnGap * (static_cast<int>(items.size()) - 1);
        for (layout::Item const& item : items) {
            width += item.sizing.kind == ui::Sizing::Kind::Fixed ? std::max(0, item.sizing.amount) : item.natural;
        }
        auto const plan = planOf(shown, width);
        int const height = std::accumulate(plan.rowHeights.begin(), plan.rowHeights.end(), 0) +
                           (_rowGap * (static_cast<int>(plan.rowHeights.size()) - 1));
        return {.width = width, .height = height};
    }
    int const columns = std::max(1, _columns);
    int unit = 0;
    for (auto const* child : shown) {
        int const span = std::clamp(spanOf(child), 1, columns);
        int const width = std::max(0, requestedSize(*child).width - (_columnGap * (span - 1)));
        unit = std::max(unit, (width + span - 1) / span);
    }
    int const width = (unit * columns) + (_columnGap * (columns - 1));
    // The width is that of all the columns; the height is that of the columns that fit the width the grid was last
    // drawn at.
    bool const follows = _minColumnWidth > 0 && _drawnWidth > 0;
    auto const plan = follows ? planOf(shown, _drawnWidth)
                              : layout::planGrid(columns, cellsOf(shown),
                                                 layout::Track{.length = width, .gap = _columnGap}, _rowGap);
    int const height = std::accumulate(plan.rowHeights.begin(), plan.rowHeights.end(), 0) +
                       (_rowGap * (static_cast<int>(plan.rowHeights.size()) - 1));
    return {.width = width, .height = height};
}

std::vector<::core::tui::Rect> GridImpl::childAreas(::core::tui::Size size) const {
    auto const shown = shownChildren();
    auto const plan = planOf(shown, size.width);
    std::vector<::core::tui::Rect> areas;
    areas.reserve(children().size());
    auto slot = plan.slots.begin();
    for (auto const* child : children()) {
        if (!child->shown() || slot == plan.slots.end()) {
            areas.emplace_back();
            continue;
        }
        auto area = layout::slotArea(plan, *slot);
        // Across a column of the grid the cell fills its width; in its row, the grid's or the cell's own
        // alignment places it.
        ui::LayoutHints const& hints = child->layout();
        layout::Bounds width = layout::boundsOf(hints.minWidth, hints.maxWidth);
        width.minimum = std::max(width.minimum, child->contentMinimumWidth());
        area.width = layout::crossExtent(hints.width, area.width, width);
        // A track places a cell drawn at its natural width at its start, centre or end; a spanning cell by its
        // first track.
        if (!_tracks.empty() && child->placedAcrossColumn()) {
            ui::Align const across = _tracks.at(static_cast<std::size_t>(slot->column)).align;
            if (across == ui::Align::Center || across == ui::Align::End) {
                int const natural = std::min(requestedSize(*child).width, area.width);
                area.x += alignedOffset(across, natural, area.width);
                area.width = natural;
            }
        }
        ui::Align const placed = hints.alignSelf.value_or(_align);
        int const height = alignedExtent(placed, hints.height, requestedSize(*child).height, area.height,
                                         layout::boundsOf(hints.minHeight, hints.maxHeight));
        area.y += alignedOffset(placed, height, area.height);
        area.height = height;
        areas.push_back(area);
        ++slot;
    }
    return areas;
}

void GridImpl::paint(::core::tui::Canvas& canvas) {
    if (_minColumnWidth > 0 && canvas.size().width != _drawnWidth) {
        // The grid's height follows its width, so its container lays it out again at the next frame.
        _drawnWidth = canvas.size().width;
        refresh();
    }
    placeChildren(childAreas(canvas.size()));
}

void PanelImpl::setTitle(std::string_view title) { assign(_title, title); }

void PanelImpl::setHeader(ui::Widget& header) {
    _header = &WidgetBase::of(header);
    syncChildren();
}

void PanelImpl::setPadding(int padding) {
    _paddingRows = layout::stepCells(padding, ui::Axis::Vertical);
    _paddingColumns = layout::stepCells(padding, ui::Axis::Horizontal);
    refresh();
}

void PanelImpl::setCollapsible(bool collapsible) { assign(_collapsible, collapsible); }

void PanelImpl::setCollapsed(bool collapsed) {
    if (collapsed && !completeEdit()) {
        return;
    }
    _collapsed = collapsed;
    syncChildren();
}

void PanelImpl::setOnToggle(std::function<void(bool)> onToggle) { _onToggle = std::move(onToggle); }

std::string PanelImpl::heading() const {
    if (!_collapsible) {
        return _title;
    }
    return (_collapsed ? "▸ " : "▾ ") + _title;
}

void PanelImpl::childAttached(WidgetBase& child) { child.setStructuralVisible(!_collapsed || &child == _header); }

void PanelImpl::childForgotten(WidgetBase& child) {
    if (&child == _header) {
        _header = nullptr;
    }
}

std::vector<WidgetBase*> PanelImpl::body() const {
    std::vector<WidgetBase*> out;
    for (auto* child : children()) {
        if (child != _header) {
            out.push_back(child);
        }
    }
    return out;
}

void PanelImpl::syncChildren() {
    for (auto* child : children()) {
        child->setStructuralVisible(!_collapsed || child == _header);
    }
    auto& shared = context();
    auto const* const focused = shared.screen->focusedComponent();
    refresh();
    // The focused widget is inside, so out of reach by now, its edit completed before the panel collapsed: losing
    // the focus commits nothing and runs no handler, unless it is the header, which stays reachable while collapsed.
    if (_collapsed && focused != nullptr && focused != &view() && isWithin(focused, view()) &&
        (_header == nullptr || !isWithin(focused, _header->view()))) {
        static_cast<void>(focusWidget(shared, focusable() ? this : nullptr));
    }
    // Last: a dialog inside that shows again takes the focus, and a field losing it may run a handler that destroys
    // this panel.
    followDialogs(shared);
}

::core::tui::Size PanelImpl::measureNatural() const {
    int const headerHeight = (_header != nullptr && _header->shown()) ? requestedSize(*_header).height : 0;
    int const headerWidth = (_header != nullptr && _header->shown()) ? requestedSize(*_header).width : 0;
    if (_collapsed) {
        return {.width = std::max(displayWidth(heading()), headerWidth + 2), .height = 1 + headerHeight};
    }
    auto const inner = stackNaturalSize(body(), ui::Axis::Vertical, 0);
    return {.width = std::max({inner.width + (2 * _paddingColumns) + 2, displayWidth(heading()) + 4, headerWidth + 2}),
            .height = inner.height + (2 * _paddingRows) + 2 + headerHeight};
}

int PanelImpl::measureContentMinimum() const {
    if (_collapsed) {
        return 0;
    }
    int content = 0;
    for (WidgetBase const* const child : body()) {
        if (child->shown()) {
            content = std::max(content, child->contentMinimumWidth());
        }
    }
    return content == 0 ? 0 : content + (2 * _paddingColumns) + 2;
}

std::vector<::core::tui::Rect> PanelImpl::childAreas(::core::tui::Size size) const {
    std::vector<::core::tui::Rect> areas(children().size());
    int const headerHeight = (_header != nullptr && _header->shown()) ? requestedSize(*_header).height : 0;
    std::vector<::core::tui::Rect> bodyAreas;
    if (!_collapsed) {
        auto const inside = ::core::tui::Rect{.x = 1,
                                              .y = 1 + headerHeight,
                                              .width = std::max(0, size.width - 2),
                                              .height = std::max(0, size.height - 2 - headerHeight)};
        bodyAreas = stackAreas(body(), layout::pad(inside, _paddingRows, _paddingColumns),
                               StackSpec{.axis = ui::Axis::Vertical});
    }
    std::size_t next = 0;
    std::size_t index = 0;
    for (auto const* const child : children()) {
        if (child == _header) {
            areas.at(index) = {.x = 1, .y = 1, .width = std::max(0, size.width - 2), .height = headerHeight};
        } else if (next < bodyAreas.size()) {
            areas.at(index) = bodyAreas.at(next++);
        }
        ++index;
    }
    // A bleeding child ends at the frame's inner edges, past the padding.
    bleedAreas(children(), areas, {.x = 1, .y = 0, .width = std::max(0, size.width - 2), .height = 0});
    return areas;
}

// The title is written into a canvas of its own between the corners rather than handed to drawBox, which shortens
// a title by bytes and so can cut a UTF-8 sequence, such as the arrow, in two.
void PanelImpl::paint(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    auto const& style = hasFocus() ? theme.buttonFocused : theme.textNormal;
    // The title is bold, as a collapsible's is.
    auto const& titleStyle = hasFocus() ? theme.buttonFocused : theme.textBold;
    if (_collapsed) {
        canvas.putString(0, 0, heading(), titleStyle);
        placeChildren(childAreas(canvas.size()));
        return;
    }
    canvas.drawBox(canvas.area(), ::core::tui::BorderStyle::Single, style);
    auto title = canvas.subcanvas({.x = 2, .y = 0, .width = std::max(0, canvas.width() - 4), .height = 1});
    title.putString(0, 0, heading(), titleStyle);
    placeChildren(childAreas(canvas.size()));
}

// A key a focused child ignored bubbles up to this view; only the panel's own focus toggles it.
::core::tui::EventResult PanelImpl::key(::core::tui::KeyEvent const& key) {
    if (!_collapsible || !hasFocus() || !isActivation(key)) {
        return ::core::tui::EventResult::Ignored;
    }
    activate();
    return ::core::tui::EventResult::Handled;
}

// Optimistic, like a checkbox: the panel folds at once, and a binding that disagrees sets it back through
// setCollapsed.
void PanelImpl::activate() {
    if (!_collapsible || !actionable()) {
        return;
    }
    _collapsed = !_collapsed;
    syncChildren();
    bool const collapsed = _collapsed;
    auto const handler = _onToggle;
    if (handler) {
        handler(collapsed);
    }
}

// A press anywhere in the panel that no child takes bubbles here, so only the title line focuses and toggles.
void PanelImpl::click(::core::tui::Point cell) {
    // Taking the focus may run a handler (a field elsewhere committing) that destroys this panel.
    if (cell.y == 0 && focusable() && focusWidget(context(), this)) {
        activate();
    }
}

namespace {

/// Whether @p widget is @p outer or lies inside it.
bool isInside(WidgetBase const* widget, WidgetBase const& outer) {
    for (; widget != nullptr; widget = widget->container()) {
        if (widget == &outer) {
            return true;
        }
    }
    return false;
}

/// One area for each of @p children: those of @p moved, a part of them in the same order, taken from @p areas, and
/// none for the others.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the whole, then the part of it.
std::vector<::core::tui::Rect> areasAmong(std::span<WidgetBase* const> children, std::span<WidgetBase* const> moved,
                                          std::span<::core::tui::Rect const> areas) {
    std::vector<::core::tui::Rect> all(children.size());
    auto next = moved.begin();
    auto area = areas.begin();
    for (auto const [child, place] : std::views::zip(children, all)) {
        if (next != moved.end() && area != areas.end() && *next == child) {
            place = *area++;
            ++next;
        }
    }
    return all;
}

/// Where @p child lies among @p areas, the areas of @p container's children; empty when the container does not say.
::core::tui::Rect areaOf(ContainerBase const& container, std::span<::core::tui::Rect const> areas,
                         WidgetBase const* child) {
    auto const children = container.children();
    if (areas.size() != children.size()) {
        return {};
    }
    auto const found = std::ranges::find(children, child);
    if (found == children.end()) {
        return {};
    }
    return areas.subspan(static_cast<std::size_t>(std::distance(children.begin(), found))).front();
}

}  // namespace

::core::tui::Size ScrollViewport::contentSize(ContainerBase const& owner) const {
    auto const children = owner.scrolledChildren();
    auto natural = stackNaturalSize(children, _axis, 0);
    // A child that stretches is as tall as the view leaves it, not as its content would have it.
    if (_axis == ui::Axis::Vertical && owner.fillsScroll() &&
        std::ranges::any_of(children, [](WidgetBase const* child) {
            return child->shown() && child->layout().height.kind == ui::Sizing::Kind::Stretch;
        })) {
        natural.height = leastColumnHeight(children, 0);
    }
    return natural;
}

std::vector<::core::tui::Rect> ScrollViewport::contentAreas(ContainerBase const& owner,
                                                            ::core::tui::Size viewport) const {
    auto const children = owner.scrolledChildren();
    auto const natural = contentSize(owner);
    // The owner's padding lies inside the scroll, around the content.
    auto const inset = owner.contentInsets();
    auto content = ::core::tui::Rect{.x = inset.width,
                                     .y = inset.height,
                                     .width = std::max(0, viewport.width - (2 * inset.width)),
                                     .height = std::max(0, viewport.height - (2 * inset.height))};
    if (_axis == ui::Axis::Vertical) {
        content.height = std::max(content.height, natural.height);
    } else {
        content.width = std::max(content.width, natural.width);
    }
    auto areas = stackAreas(children, content, StackSpec{.axis = _axis});
    if (_axis == ui::Axis::Vertical) {
        bleedAreas(children, areas, {.x = 0, .y = 0, .width = viewport.width, .height = 0});
    }
    return areasAmong(owner.children(), children, areas);
}

std::vector<::core::tui::Rect> ScrollViewport::childAreas(ContainerBase const& owner, ::core::tui::Size size) const {
    auto areas = contentAreas(owner, size);
    bool const vertical = _axis == ui::Axis::Vertical;
    for (auto& area : areas) {
        if (!area.empty()) {
            area = area.offset(vertical ? 0 : -_offset, vertical ? -_offset : 0);
        }
    }
    return areas;
}

// Walks down from this scroll's child to the focused widget, each container saying where the next one lies inside
// it. Where one does not say, or puts the next out of its own area, the last area known is the answer.
std::optional<::core::tui::Rect> ScrollViewport::focusedArea(ContainerBase const& owner,
                                                             ::core::tui::Size viewport) const {
    return areaInside(owner, viewport, owner.context().ownerOf(owner.context().screen->focusedComponent()));
}

std::optional<::core::tui::Rect> ScrollViewport::areaInside(ContainerBase const& owner, ::core::tui::Size viewport,
                                                            WidgetBase const* inner) const {
    std::vector<WidgetBase const*> chain;
    for (auto const* widget = inner; widget != nullptr; widget = widget->container()) {
        chain.push_back(widget);
        if (widget->container() == &owner) {
            break;
        }
    }
    if (chain.empty() || chain.back()->container() != &owner) {
        return std::nullopt;
    }
    auto area = areaOf(owner, contentAreas(owner, viewport), chain.back());
    for (auto const [within, outer] :
         std::views::zip(chain | std::views::reverse | std::views::drop(1), chain | std::views::reverse)) {
        auto const* const container = dynamic_cast<ContainerBase const*>(outer);
        if (container == nullptr || area.empty()) {
            break;
        }
        auto const place = areaOf(*container, container->childAreas(area.size()), within);
        auto const placed = place.offset(area.x, area.y).intersect(area);
        if (place.empty() || placed.empty()) {
            break;
        }
        area = placed;
    }
    if (area.empty()) {
        return std::nullopt;
    }
    return area;
}

// Moving the view where the user asked does not count as a change: the focused widget's place in the content and
// the view's size are what is compared.
void ScrollViewport::followFocus(ContainerBase const& owner, ::core::tui::Size viewport) {
    auto const* const focused = owner.context().screen->focusedComponent();
    // By the widgets and not by the views: a dialog's content is not under the dialog's own view.
    WidgetBase const* const holder = owner.context().ownerOf(focused);
    if (holder == nullptr || holder == &owner || !isInside(holder, owner)) {
        _followed = {};
        return;
    }
    Followed const now = followed(owner, viewport);
    if (now == _followed) {
        return;
    }
    _followed = now;
    if (now.area.empty()) {
        return;
    }
    bool const vertical = _axis == ui::Axis::Vertical;
    int const first = vertical ? now.area.y : now.area.x;
    int const last = first + (vertical ? now.area.height : now.area.width);
    // A widget taller than the view cannot be shown whole, so its own row in use is what is kept in view.
    if (vertical && now.row && last - first > _viewport) {
        int const line = first + *now.row;
        _offset = std::clamp(_offset, line + 1 - _viewport, line);
        return;
    }
    if (last > _offset + _viewport) {
        _offset = last - _viewport;
    }
    _offset = std::min(_offset, first);
}

ScrollViewport::Followed ScrollViewport::followed(ContainerBase const& owner, ::core::tui::Size viewport) const {
    auto const* const focused = owner.context().screen->focusedComponent();
    auto const* const widget = owner.context().ownerOf(focused);
    return {.view = focused,
            .area = focusedArea(owner, viewport).value_or(::core::tui::Rect{}),
            .viewport = viewport,
            .row = widget != nullptr ? widget->focusRow() : std::nullopt};
}

void ScrollViewport::paint(ContainerBase const& owner, ::core::tui::Canvas& canvas) {
    settle(owner, canvas.size());
    owner.placeChildren(childAreas(owner, canvas.size()));
}

void ScrollViewport::settle(ContainerBase const& owner, ::core::tui::Size viewport) {
    _viewportSize = viewport;
    bool const vertical = _axis == ui::Axis::Vertical;
    auto const natural = contentSize(owner);
    _viewport = vertical ? viewport.height : viewport.width;
    auto const inset = owner.contentInsets();
    _extent = std::max(_viewport, vertical ? natural.height + (2 * inset.height) : natural.width + (2 * inset.width));
    followFocus(owner, viewport);
    _offset = std::clamp(_offset, 0, _extent - _viewport);
}

// A move the user asked for counts as having followed the focus as it is now, so the next frame does not undo it
// when the focus moved since the last one.
bool ScrollViewport::scrollBy(ContainerBase const& owner, int cells) {
    int const target = std::clamp(_offset + cells, 0, std::max(0, _extent - _viewport));
    if (target == _offset) {
        return false;
    }
    _offset = target;
    _followed = followed(owner, _viewportSize);
    owner.refresh();
    return true;
}

bool ScrollViewport::wheel(ContainerBase const& owner, int delta) { return scrollBy(owner, delta); }

std::optional<int> ScrollViewport::revealRow(ContainerBase const& owner, WidgetBase const& inner, int row) {
    if (_axis != ui::Axis::Vertical) {
        return std::nullopt;
    }
    auto const area = areaInside(owner, _viewportSize, &inner);
    if (!area) {
        return std::nullopt;
    }
    int const line = area->y + row;
    if (line + 1 > _offset + _viewport) {
        _offset = line + 1 - _viewport;
    }
    _offset = std::max(0, std::min(_offset, line));
    _followed = followed(owner, _viewportSize);
    owner.refresh();
    return line - _offset;
}

void revealInScrolls(WidgetBase const& widget, int row) {
    WidgetBase const* inner = &widget;
    for (ContainerBase* scroll = widget.container(); scroll != nullptr; scroll = scroll->container()) {
        if (auto const line = scroll->revealRow(*inner, row)) {
            inner = scroll;
            row = *line;
        }
    }
}

// Each widget below says whether it wants the focus; a scroll among them asks its own content in turn.
bool ScrollViewport::wantsFocus(ContainerBase const& owner) {
    std::vector<WidgetBase const*> pending{owner.children().begin(), owner.children().end()};
    while (!pending.empty()) {
        auto const* const widget = pending.back();
        pending.pop_back();
        if (!widget->actionable()) {
            continue;
        }
        if (widget->wantsFocus()) {
            return false;
        }
        if (auto const* const container = dynamic_cast<ContainerBase const*>(widget)) {
            pending.insert(pending.end(), container->children().begin(), container->children().end());
        }
    }
    return true;
}

::core::tui::EventResult ScrollViewport::key(ContainerBase const& owner, ::core::tui::KeyEvent const& key) {
    using ::core::tui::KeyCode;
    if (::core::tui::withoutLockKeys(key.modifiers) != ::core::tui::Modifier::None) {
        return ::core::tui::EventResult::Ignored;
    }
    bool const vertical = _axis == ui::Axis::Vertical;
    int const page = std::max(1, _viewport - 1);
    int cells = 0;
    if (key.key == (vertical ? KeyCode::Up : KeyCode::Left)) {
        cells = -1;
    } else if (key.key == (vertical ? KeyCode::Down : KeyCode::Right)) {
        cells = 1;
    } else if (key.key == KeyCode::PageUp) {
        cells = -page;
    } else if (key.key == KeyCode::PageDown) {
        cells = page;
    } else if (key.key == KeyCode::Home) {
        cells = -_offset;
    } else if (key.key == KeyCode::End) {
        cells = _extent - _viewport - _offset;
    }
    return cells != 0 && scrollBy(owner, cells) ? ::core::tui::EventResult::Handled
                                                : ::core::tui::EventResult::Ignored;
}

namespace {

/// The widget @p component belongs to: the one whose view it is, the one whose open popup it is (a dropdown's
/// list), or the open dialog whose box it is; null for any other component.
WidgetBase* focusOwner(Context const& context, ::core::tui::Component const* component) {
    if (auto* const owner = context.ownerOf(component)) {
        return owner;
    }
    auto const popup = std::ranges::find_if(
        context.popups, [component](WidgetBase const* owner) { return owner->openPopup() == component; });
    if (popup != context.popups.end()) {
        return *popup;
    }
    auto const found = std::ranges::find_if(
        context.openDialogs, [component](ContainerBase* dialog) { return &dialog->host() == component; });
    return found == context.openDialogs.end() ? nullptr : *found;
}

/// Hands the focus to @p target when it is still there and can take it, and is not behind the open dialog on top;
/// else to the first focusable widget of that dialog, or of the roots when none is open — nowhere only when nothing
/// can take it. A dialog as @p target, which stands for its box, never takes the focus itself: the focus goes into
/// the dialog on top, which is that one when it is still open and nothing lies over it.
void returnFocus(Context& context, WidgetBase* target) {
    auto* const dialog = activeDialog(context);
    bool const reachable = target != nullptr && (dialog == nullptr || isWithin(&target->view(), dialog->host()));
    if (reachable && focusWidget(context, target)) {
        return;
    }
    static_cast<void>(focusWidget(context, nullptr));
    moveFocus(context, Direction::Forward);
}

/// `enterDialog`, telling a dialog that the handler run by the old focus leaving opens which widget the focus left:
/// @p leaving, watched meanwhile.
void enterFrom(Context& context, WidgetBase* leaving) {
    WidgetBase* watched = leaving;
    context.watches.push_back(&watched);
    auto* const outer = std::exchange(context.focusLeaving, &watched);
    enterDialog(context);
    context.focusLeaving = outer;
    std::erase(context.watches, &watched);
}

}  // namespace

/// The dialog's box: an overlay that paints the border and the title and holds the children's views. Focusable, so
/// that Esc reaches it while the dialog holds nothing focusable.
class OverlayCore::Frame final : public ::core::tui::Component {
public:
    explicit Frame(OverlayCore& owner) : _owner{&owner} {}
    void render(::core::tui::Canvas& canvas) override { _owner->paintFrame(canvas); }
    [[nodiscard]] ::core::tui::Size preferredSize() const override { return _owner->frameSize(); }
    [[nodiscard]] bool visible() const noexcept override { return Component::visible() && _owner->showsFrame(); }
    [[nodiscard]] bool focusable() const override { return true; }
    /// onDismiss may destroy the dialog and this box with it, so nothing is touched after the call.
    [[nodiscard]] ::core::tui::EventResult onEvent(::core::tui::InputEvent const& event) override {
        return _owner->frameEvent(event);
    }

private:
    OverlayCore* _owner;
};

/// The rows of the box that its content has: it holds the content's views, so that what is scrolled out of them is not
/// drawn over the title or the footer.
class OverlayCore::Body final : public ::core::tui::Component {
public:
    explicit Body(OverlayCore& owner) : _owner{&owner} {}
    void render(::core::tui::Canvas& /*canvas*/) override {}
    /// A pointer event is the box's, in the box's cells; core::tui made it relative to these rows. Any other event
    /// goes on to the box by itself.
    [[nodiscard]] ::core::tui::EventResult onEvent(::core::tui::InputEvent const& event) override {
        auto const* const mouse = std::get_if<::core::tui::MouseEvent>(&event);
        if (mouse == nullptr) {
            return ::core::tui::EventResult::Ignored;
        }
        auto inBox = *mouse;
        inBox.x += area().x;
        inBox.y += area().y;
        return _owner->frameEvent(inBox);
    }

private:
    OverlayCore* _owner;
};

OverlayCore::OverlayCore(ContainerBase& self, std::optional<ui::Side> side)
    : _self{&self}, _side{side}, _frame{std::make_unique<Frame>(*this)}, _body{std::make_unique<Body>(*this)} {
    _frame->addChild(*_body);
}

OverlayCore::~OverlayCore() { closeFrame(); }

void OverlayCore::setOpen(bool open) {
    if (open) {
        openFrame();
    } else {
        closeFrame();
    }
}

void OverlayCore::setTitle(std::string_view title) {
    _title = std::string{title};
    _self->refresh();
}

void OverlayCore::setDescription(std::string_view description) {
    _description = std::string{description};
    _descriptionRuns.clear();
    _self->refresh();
}

void OverlayCore::setDescriptionSpans(std::vector<ui::TextSpan> const& spans) {
    _description = ui::spansText(spans);
    _descriptionRuns = spans;
    _self->refresh();
}

void OverlayCore::setSheet(bool sheet) {
    _sheet = sheet;
    _self->refresh();
}

void OverlayCore::setDismissLabel(std::string_view label) {
    _dismissLabel = std::string{label};
    _self->refresh();
}

void OverlayCore::setHeadNote(std::string_view note) {
    _headNote = std::string{note};
    _self->refresh();
}

void OverlayCore::setFooterNote(std::string_view note) {
    _footerNote = std::string{note};
    _self->refresh();
}

void OverlayCore::setCloseButton(bool shown) {
    _closeButton = shown;
    _self->refresh();
}

int OverlayCore::closeControlWidth() const { return displayWidth(_dismissLabel) + 2; }

int OverlayCore::trailingWidth() const {
    int const control = hasCloseControl() ? closeControlWidth() : 0;
    int const note = displayWidth(_headNote);
    return note + control + (note != 0 && control != 0 ? 1 : 0);
}

// A sheet's control leads the row; a head's close control ends it, against the box's inside edge.
std::pair<int, int> OverlayCore::dismissCells() const {
    if (hasCloseControl()) {
        return {frameSize().width - 2 - closeControlWidth(), closeControlWidth()};
    }
    return {2, closeControlWidth()};
}

::core::tui::Size FooterImpl::measureNatural() const { return stackNaturalSize(children(), ui::Axis::Horizontal, 1); }

std::vector<::core::tui::Rect> FooterImpl::childAreas(::core::tui::Size size) const {
    ::core::tui::Size const natural = naturalSize();
    int const width = std::min(size.width, natural.width);
    return stackAreas(children(), {.x = size.width - width, .y = 0, .width = width, .height = size.height},
                      StackSpec{.axis = ui::Axis::Horizontal, .gap = 1});
}

void FooterImpl::paint(::core::tui::Canvas& canvas) { placeChildren(childAreas(canvas.size())); }

// The overlay knows its footer before the footer is attached: that decides which part of the box holds its view.
ui::ContainerWidget& OverlayFooter::of(ContainerBase& overlay, OverlayCore& core) {
    if (_footer == nullptr) {
        _footer = std::make_unique<FooterImpl>(overlay.context());
        core.setFooter(_footer.get());
        overlay.attach(*_footer);
    }
    overlay.move(*_footer, overlay.children().size());
    return *_footer;
}

::core::tui::Component& OverlayCore::hostOf(WidgetBase const& child) const noexcept {
    return &child == _footer ? *_frame : *_body;
}

std::vector<WidgetBase*> OverlayCore::contentChildren() const {
    std::vector<WidgetBase*> content{_self->children().begin(), _self->children().end()};
    std::erase(content, _footer);
    return content;
}

int OverlayCore::footerHeight(int rows) const {
    return _footer != nullptr && _footer->shown() ? std::min(rows, requestedSize(*_footer).height) : 0;
}

// A description takes the first row inside the frame and a rule the second, so the content starts two rows lower. The
// footer stands at the bottom of the box, under content that has the rest of its height: content taller than the box
// would otherwise leave the footer, and its actions, no row at all.
::core::tui::Rect OverlayCore::bodyArea(::core::tui::Size size) const {
    int const head = _description.empty() ? 0 : 2;
    int const rows = std::max(0, size.height - 2 - head - footerNoteRows());
    return {.x = 2, .y = 1 + head, .width = std::max(0, size.width - 4), .height = rows - footerHeight(rows)};
}

// The rows a scroll at the end of the content keeps before the box scrolls around it: enough to see what it moves.
constexpr int kLeastScrollRows = 3;

// A scroll that ends the content is what the application chose to have moved: it gives up rows first, and what stands
// over it stays in view.
bool OverlayCore::scrolls(int height) const {
    auto const content = contentChildren();
    int need = leastColumnHeight(content, 0);
    auto const last =
        std::ranges::find_if(content | std::views::reverse, [](WidgetBase const* child) { return child->shown(); });
    if (last != content.rend()) {
        auto const* const scroll = dynamic_cast<ScrollImpl const*>(*last);
        if (scroll != nullptr && scroll->axis() == ui::Axis::Vertical &&
            scroll->layout().height.kind == ui::Sizing::Kind::Content) {
            need -= std::max(0, leastColumnHeight(std::span{&*last, 1}, 0) - kLeastScrollRows);
        }
    }
    return need > height;
}

std::vector<::core::tui::Rect> OverlayCore::childAreas(::core::tui::Size size) const {
    auto const body = bodyArea(size);
    auto const content = contentChildren();
    auto areas = scrolls(body.height)
                     ? _scroller.childAreas(*_self, body.size())
                     : areasAmong(_self->children(), content,
                                  stackAreas(content, {.x = 0, .y = 0, .width = body.width, .height = body.height},
                                             StackSpec{.axis = ui::Axis::Vertical}));
    int const below = body.y + body.height;
    for (auto const [child, area] : std::views::zip(_self->children(), areas)) {
        if (child == _footer) {
            area = {.x = body.x,
                    .y = below,
                    .width = body.width,
                    .height = std::max(0, size.height - 1 - footerNoteRows() - below)};
        }
    }
    return areas;
}

std::optional<int> OverlayCore::revealRow(WidgetBase const& inner, int row) {
    return scrollsNow() ? _scroller.revealRow(*_self, inner, row) : std::nullopt;
}

bool OverlayCore::showsFrame() const {
    if (!_open || !_self->shown()) {
        return false;
    }
    WidgetBase const* inner = _self;
    for (ContainerBase const* outer = _self->container(); outer != nullptr;
         inner = outer, outer = outer->container()) {
        if (!outer->shown() || !outer->letsChildAct(*inner)) {
            return false;
        }
    }
    return true;
}

::core::tui::Size OverlayCore::frameSize() const {
    auto const inner = stackNaturalSize(_self->children(), ui::Axis::Vertical, 0);
    auto const area = _self->context().screen->viewportArea();
    if (_sheet && !_side.has_value()) {
        return {.width = area.width, .height = area.height};
    }
    int const titleRow = displayWidth(_title) + trailingWidth() + (trailingWidth() != 0 && !_title.empty() ? 1 : 0);
    int const width =
        std::max({inner.width + 4, titleRow + 4, displayWidth(_description) + 4, displayWidth(_footerNote) + 4});
    int const head = _description.empty() ? 0 : 2;
    if (_side.has_value()) {
        return {.width = std::min(width, area.width), .height = area.height};
    }
    return {
        .width = std::min(width, area.width),
        .height = std::min(inner.height + 2 + head + footerNoteRows(), area.height),
    };
}

// A dialog is centred, or placed by its anchor; a drawer stands against its side, the whole height of the screen.
::core::tui::Point OverlayCore::framePosition() const {
    auto const& screen = *_self->context().screen;
    if (_sheet && !_side.has_value()) {
        auto const area = screen.viewportArea();
        return {.x = area.x, .y = area.y};
    }
    if (_anchor) {
        if (std::optional<::core::tui::Rect> const target = _anchor()) {
            auto const area = screen.viewportArea();
            auto const size = frameSize();
            int const below = target->y + target->height;
            int const y =
                below + size.height <= area.y + area.height ? below : std::max(area.y, target->y - size.height);
            int const x = std::clamp(target->x, area.x, std::max(area.x, area.x + area.width - size.width));
            return {.x = x, .y = y};
        }
    }
    if (!_side.has_value()) {
        return centredIn(screen, frameSize());
    }
    auto const area = screen.viewportArea();
    int const left = *_side == ui::Side::Start ? area.x : area.x + area.width - frameSize().width;
    return {.x = left, .y = area.y};
}

// The title is written into a canvas of its own between the corners, as a panel's is: drawBox shortens a title by
// bytes and so can cut a UTF-8 sequence in two.
void OverlayCore::paintFrame(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    blankCutCells(canvas.buffer(), canvas.area());
    canvas.fill(canvas.area(), ' ', theme.dialogBackground);
    canvas.drawBox(canvas.area(), ::core::tui::BorderStyle::Single, theme.dialogBorder);
    int const rowWidth = std::max(0, canvas.width() - 4);
    int const trailing = trailingWidth();
    // The title gives up the cells the trailing note and control take, and one between.
    auto title = canvas.subcanvas(
        {.x = 2, .y = 0, .width = std::max(0, rowWidth - trailing - (trailing != 0 ? 1 : 0)), .height = 1});
    if (_sheet) {
        std::string const control = "[" + _dismissLabel + "]";
        title.putString(0, 0, control, theme.dialogTitle);
        title.putString(0, displayWidth(control) + 1, _title, theme.dialogTitle);
    } else {
        title.putString(0, 0, _title, theme.dialogTitle);
    }
    if (trailing != 0) {
        auto tail = canvas.subcanvas({.x = 2, .y = 0, .width = rowWidth, .height = 1});
        int column = rowWidth - trailing;
        if (!_headNote.empty()) {
            tail.putString(0, column, _headNote, theme.textMuted);
            column += displayWidth(_headNote) + 1;
        }
        if (hasCloseControl()) {
            tail.putString(0, column, "[" + _dismissLabel + "]", theme.dialogTitle);
        }
    }
    if (!_footerNote.empty() && canvas.height() > 2) {
        auto line = canvas.subcanvas({.x = 2, .y = canvas.height() - 2, .width = rowWidth, .height = 1});
        line.putString(0, 0, splitLines(_footerNote).front(), theme.textMuted);
    }
    if (!_description.empty() && canvas.height() > 3) {
        // One row, clipped at the frame's width like any terminal text, then a rule across the frame's inside.
        auto line = canvas.subcanvas({.x = 2, .y = 1, .width = std::max(0, canvas.width() - 4), .height = 1});
        if (_descriptionRuns.empty()) {
            line.putString(0, 0, splitLines(_description).front(), theme.textMuted);
        } else {
            paintRuns(line, _descriptionRuns, theme.textMuted, false);
        }
        for (int column = 1; column + 1 < canvas.width(); ++column) {
            canvas.putString(2, column, "─", theme.dialogBorder);
        }
    }
    auto const body = bodyArea(canvas.size());
    _body->setArea(body);
    if (scrolls(body.height)) {
        _scroller.settle(*_self, body.size());
    }
    _self->placeChildren(childAreas(canvas.size()));
}

// The wheel scrolls the content, and a press on the title's control dismisses. A press also ends a press whose
// release never came, as a press on a widget does.
void OverlayCore::mouseEvent(::core::tui::MouseEvent const& mouse) {
    using enum ::core::tui::MouseEvent::Type;
    if ((mouse.type == ScrollUp || mouse.type == ScrollDown) && _open && _self->actionable() && scrollsNow()) {
        static_cast<void>(_scroller.wheel(*_self, mouse.type == ScrollUp ? -1 : 1));
    }
    if (mouse.type != Press) {
        return;
    }
    _self->context().endPress();
    _self->context().ignoredPress = {};
    // core::tui made the event relative to the box, so this is the cell in it.
    auto const [first, width] = dismissCells();
    int const column = mouse.x - 1;
    bool const onDismiss =
        (_sheet || hasCloseControl()) && mouse.y - 1 == 0 && column >= first && column < first + width;
    if (onDismiss && mouse.button == 0 && _open && _self->actionable()) {
        dismiss();
    }
}

// A pointer event here reached no widget inside: it goes nowhere, and in particular not to the tree behind.
::core::tui::EventResult OverlayCore::frameEvent(::core::tui::InputEvent const& event) {
    if (escapeEndsDrag(_self->context(), event)) {
        return ::core::tui::EventResult::Handled;
    }
    if (auto const* const mouse = std::get_if<::core::tui::MouseEvent>(&event)) {
        mouseEvent(*mouse);
        return ::core::tui::EventResult::Handled;
    }
    auto const* const key = std::get_if<::core::tui::KeyEvent>(&event);
    // The overlay's own chords, before Escape dismisses it: its widget is no ancestor of the box's views.
    if (key != nullptr && _open && _self->actionable()) {
        if (auto const result = _self->chord(*key); result != ::core::tui::EventResult::Ignored) {
            return result;
        }
        if (scrollsNow() && _scroller.key(*_self, *key) == ::core::tui::EventResult::Handled) {
            return ::core::tui::EventResult::Handled;
        }
    }
    if (key == nullptr || key->key != ::core::tui::KeyCode::Escape || !_open || !_dismissible ||
        !_self->actionable()) {
        return ::core::tui::EventResult::Ignored;
    }
    dismiss();
    return ::core::tui::EventResult::Handled;
}

// The dismissal closes the overlay first, as a toolkit's does: an application that keeps it open opens it again.
void OverlayCore::dismiss() {
    auto const handler = _onDismiss;
    closeFrame();
    if (handler) {
        handler();
    }
}

bool OverlayCore::holdsFocus() const {
    auto const* const focused = _self->context().screen->focusedComponent();
    return focused == nullptr || focused == _frame.get() || isInside(focusOwner(_self->context(), focused), *_self);
}

// Hidden and shown again, a box is drawn after every box shown before it; the dialogs keep the order of their boxes.
void OverlayCore::raiseNested() {
    auto& dialogs = _self->context().openDialogs;
    auto& screen = *_self->context().screen;
    std::vector<ContainerBase*> nested;
    std::ranges::copy_if(dialogs, std::back_inserter(nested),
                         [this](ContainerBase const* dialog) { return dialog != _self && isInside(dialog, *_self); });
    for (auto* dialog : nested) {
        std::erase(dialogs, dialog);
        dialogs.push_back(dialog);
        auto& frame = dialog->host();
        screen.hideOverlay(frame);
        screen.showOverlay(frame, dialog->overlay() != nullptr ? dialog->overlay()->framePosition()
                                                               : centredIn(screen, frame.preferredSize()));
    }
}

void OverlayCore::returnFocusTo(WidgetBase* widget) {
    forgetRestore();
    if (widget != nullptr) {
        _restore = widget;
        _self->context().watches.push_back(&_restore);
    }
}

void OverlayCore::forgetRestore() noexcept {
    std::erase(_self->context().watches, &_restore);
    _restore = nullptr;
}

// The box's bounds are emptied before it shows: it was last drawn wherever it was then, with whatever it held.
// A dialog opened inside a closed or hidden one takes no focus until its box shows. With the focus nowhere, it is
// on its way out of a widget for a dialog opening further out, whose handler opened this one: that widget is the
// one to go back to. The focus moves last: the old focus leaving runs a handler when it is a field with typed
// text, and that handler may destroy this dialog.
void OverlayCore::openFrame() {
    if (_open) {
        return;
    }
    auto& shared = _self->context();
    auto& screen = *shared.screen;
    _open = true;
    shared.openDialogs.push_back(_self);
    _frame->setScreenBounds({});
    forgetDrawnBounds(*_frame);
    screen.showOverlay(*_frame, framePosition());
    raiseNested();
    markFramed();
    countSpinners(shared);
    _self->refresh();
    if (!_framed) {
        return;
    }
    auto* owner = focusOwner(shared, screen.focusedComponent());
    if (owner == nullptr && shared.focusLeaving != nullptr) {
        owner = *shared.focusLeaving;
    }
    returnFocusTo(isInside(owner, *_self) ? nullptr : owner);
    enterFrom(shared, _restore);
}

void OverlayCore::markFramed() {
    for (auto* const entry : _self->context().openDialogs) {
        auto* const dialog = entry->overlay();
        if (dialog != nullptr && dialog != this && isInside(entry, *_self)) {
            dialog->_framed = dialog->_frame->visible();
        }
    }
    _framed = _open && _frame->visible();
}

// The widget the focus leaves is the one to go back to, unless the dialog knows one from when it opened. The focus
// moves last, as when opening.
void OverlayCore::regainFocus() {
    auto& shared = _self->context();
    if (activeDialog(shared) != _self) {
        return;
    }
    auto* const owner = focusOwner(shared, shared.screen->focusedComponent());
    if (owner != nullptr && isInside(owner, *_self)) {
        return;
    }
    if (_restore == nullptr) {
        returnFocusTo(owner);
    }
    enterFrom(shared, _restore);
}

// The dialog keeps the widget to go back to: closing hands the focus there again.
void OverlayCore::releaseFocus() {
    if (holdsFocus()) {
        returnFocus(_self->context(), _restore);
    }
}

// Each step may run a handler that destroys dialogs, so the list is searched afresh after each.
void OverlayCore::followFrames(Context& context) {
    for (;;) {
        OverlayCore* changed = nullptr;
        for (auto* const entry : context.openDialogs) {
            auto* const dialog = entry->overlay();
            if (dialog != nullptr && dialog->_framed != dialog->_frame->visible()) {
                changed = dialog;
                break;
            }
        }
        if (changed == nullptr) {
            return;
        }
        changed->_framed = !changed->_framed;
        if (changed->_framed) {
            changed->regainFocus();
        } else {
            changed->releaseFocus();
        }
    }
}

void followDialogs(Context& context) { OverlayCore::followFrames(context); }

// Nothing here runs a handler: a dropdown inside closes its list quietly, and a field inside commits nothing as the
// focus leaves it, the dialog being closed by then. The focus moves last all the same.
void OverlayCore::closeFrame() {
    if (!_open) {
        return;
    }
    auto& shared = _self->context();
    _open = false;
    markFramed();
    countSpinners(shared);
    closeUnreachablePopups(shared);
    bool const focusInside = holdsFocus();
    std::erase(shared.openDialogs, _self);
    shared.screen->hideOverlay(*_frame);
    _self->refresh();
    auto* const restore = _restore;
    forgetRestore();
    if (focusInside) {
        returnFocus(shared, restore);
    }
}

SpotlightImpl::SpotlightImpl(Context& context) : TuiContainer{context}, _overlay{*this, std::nullopt} {
    adopt(makeView(*this));
    _overlay.setDismissible(false);
    _overlay.setAnchor([this] -> std::optional<::core::tui::Rect> {
        _placedBy = anchorRect();
        return _placedBy;
    });
    context.spotlights.push_back(this);
}

SpotlightImpl::~SpotlightImpl() {
    std::erase(context().spotlights, this);
    if (context().spotlit == _ringed) {
        context().spotlit = nullptr;
    }
    _overlay.setOpen(false);
}

std::optional<::core::tui::Rect> SpotlightImpl::anchorRect() const {
    if (_ringed == nullptr) {
        return std::nullopt;
    }
    auto const bounds = _ringed->view().screenBounds();
    return bounds.width > 0 && bounds.height > 0 ? std::optional<::core::tui::Rect>{bounds} : std::nullopt;
}

void SpotlightImpl::setOpen(bool open) {
    _overlay.setOpen(open);
    resolve();
    context().spotlit = _overlay.isOpen() ? _ringed : nullptr;
    refresh();
}

void SpotlightImpl::setTarget(std::optional<std::string> testId) {
    _target = std::move(testId);
    resolve();
}

void SpotlightImpl::resolve() {
    if (_resolving) {
        return;
    }
    _resolving = true;
    WidgetBase* found = nullptr;
    if (_target) {
        for (auto const& [view, candidate] : context().owners) {
            static_cast<void>(view);
            bool const better = found == nullptr || candidate->sequence() < found->sequence();
            if (better && candidate->testId() == *_target && candidate != this &&
                !isWithin(&candidate->view(), _overlay.frame()) && candidate->displayed()) {
                found = candidate;
            }
        }
    }
    bool const was = _ringed != nullptr;
    bool const moved = found != _ringed;
    _ringed = found;
    context().spotlit = _overlay.isOpen() ? found : nullptr;
    _resolving = false;
    // Only a change redraws: every frame asks, and a redraw each time would draw for ever.
    if (moved) {
        refresh();
    }
    if ((found != nullptr) != was && _onChanged) {
        auto const handler = _onChanged;
        handler(found != nullptr);
    }
}

// ── Tree ──────────────────────────────────────────────────────────────────

void TreeImpl::setRows(std::vector<ui::TreeRow> const& rows) {
    // The focus stays on its row while the rows change, and goes to the nearest row above it that is still shown when
    // its row is gone.
    _focused = ui::treeFocusAfter(_rows, rows, _focused);
    _rows = rows;
    refresh();
}

void TreeImpl::setSelected(std::optional<ui::Key> const& key) { assign(_selected, key); }

std::optional<std::size_t> TreeImpl::focusedIndex() const {
    return _focused ? ui::treeIndexOf(_rows, *_focused) : std::nullopt;
}

::core::tui::Size TreeImpl::measureNatural() const {
    auto size = stackNaturalSize(children(), ui::Axis::Vertical, 0);
    int widest = 2;
    for (ui::TreeRow const& row : _rows) {
        widest = std::max(widest, prefixOf(row));
    }
    size.width += widest;
    return size;
}

std::vector<::core::tui::Rect> TreeImpl::childAreas(::core::tui::Size size) const {
    auto areas = stackAreas(children(), {.x = 0, .y = 0, .width = size.width, .height = size.height},
                            StackSpec{.axis = ui::Axis::Vertical});
    for (std::size_t index = 0; index < areas.size() && index < _rows.size(); ++index) {
        int const prefix = std::min(prefixOf(_rows.at(index)), areas.at(index).width);
        areas.at(index).x += prefix;
        areas.at(index).width -= prefix;
    }
    return areas;
}

void TreeImpl::paint(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    auto const areas = childAreas(canvas.size());
    for (std::size_t index = 0; index < areas.size() && index < _rows.size(); ++index) {
        ui::TreeRow const& row = _rows.at(index);
        int const column = 2 * row.depth;
        std::string mark = "  ";
        if (row.hasChildren) {
            mark = row.expanded ? "▾ " : "▸ ";
        }
        bool const focused = hasFocus() && _focused && row.key == *_focused;
        bool const selected = _selected && row.key == *_selected;
        auto const* style = &theme.textNormal;
        if (focused) {
            style = &theme.buttonFocused;
        } else if (selected) {
            style = &theme.listItemSelected;
        }
        canvas.putString(areas.at(index).y, column, mark, *style);
    }
    placeChildren(areas);
}

void TreeImpl::apply(ui::TreeStep const& step) {
    if (step.focus && *step.focus < _rows.size()) {
        _focused = _rows.at(*step.focus).key;
        refresh();
        revealRowAt(*step.focus);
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

std::optional<int> TreeImpl::focusRow() const {
    auto const found = std::ranges::find_if(_rows, [this](ui::TreeRow const& row) { return row.key == _focused; });
    auto const index = static_cast<std::size_t>(std::distance(_rows.begin(), found));
    if (found == _rows.end() || index >= children().size()) {
        return std::nullopt;
    }
    return stackNaturalSize(children().first(index), ui::Axis::Vertical, 0).height;
}

// The row's place is its children's natural heights above it, not the drawn bounds, which a scroll may clip.
void TreeImpl::revealRowAt(std::size_t index) {
    auto const rows = children();
    if (index >= rows.size()) {
        return;
    }
    int const top = stackNaturalSize(rows.first(index), ui::Axis::Vertical, 0).height;
    int const bottom = top + std::max(1, stackNaturalSize(rows.subspan(index, 1), ui::Axis::Vertical, 0).height) - 1;
    revealInScrolls(*this, bottom);
    revealInScrolls(*this, top);
}

::core::tui::EventResult TreeImpl::key(::core::tui::KeyEvent const& key) {
    using ::core::tui::KeyCode;
    using ::core::tui::Modifier;
    auto const index = focusedIndex();
    if (!hasFocus() || !index) {
        return ::core::tui::EventResult::Ignored;
    }
    Modifier const modifiers = ::core::tui::withoutLockKeys(key.modifiers);
    std::optional<ui::TreeKey> named;
    if (key.codepoint == U'*') {
        // Typed with Shift on most layouts, so the modifiers are not asked.
        named = ui::TreeKey::OpenSiblings;
    } else if (modifiers == Modifier::None) {
        if (key.key == KeyCode::Up) {
            named = ui::TreeKey::Up;
        } else if (key.key == KeyCode::Down) {
            named = ui::TreeKey::Down;
        } else if (key.key == KeyCode::Left) {
            named = ui::TreeKey::Left;
        } else if (key.key == KeyCode::Right) {
            named = ui::TreeKey::Right;
        } else if (key.key == KeyCode::Home) {
            named = ui::TreeKey::Home;
        } else if (key.key == KeyCode::End) {
            named = ui::TreeKey::End;
        } else if (key.key == KeyCode::Enter) {
            named = ui::TreeKey::Enter;
        }
    } else if (modifiers == Modifier::Ctrl) {
        if (key.key == KeyCode::Up) {
            named = ui::TreeKey::MoveUp;
        } else if (key.key == KeyCode::Down) {
            named = ui::TreeKey::MoveDown;
        } else if (key.key == KeyCode::Left) {
            named = ui::TreeKey::MoveOut;
        } else if (key.key == KeyCode::Right) {
            named = ui::TreeKey::MoveIn;
        }
    }
    if (!named) {
        return ::core::tui::EventResult::Ignored;
    }
    apply(ui::treeStep(_rows, *index, *named, _movable));
    return ::core::tui::EventResult::Handled;
}

void TreeImpl::click(::core::tui::Point cell) {
    // The laid-out size, as `cell` counts from the tree's own top: a scroll may draw only a part of it.
    auto const areas = childAreas(view().area().size());
    // The row the press is on; none below the last one.
    std::optional<std::size_t> hit;
    for (std::size_t index = 0; index < areas.size() && index < _rows.size(); ++index) {
        ::core::tui::Rect const& area = areas.at(index);
        if (area.y <= cell.y && cell.y < area.y + area.height) {
            hit = index;
        }
    }
    if (!hit || !focusable() || !focusWidget(context(), this)) {
        return;
    }
    ui::TreeRow const& row = _rows.at(*hit);
    ui::TreeStep step;
    step.focus = hit;
    if (row.hasChildren && cell.x == 2 * row.depth) {
        step.toggles.push_back({.key = row.key, .open = !row.expanded});
    } else {
        step.select = row.key;
    }
    apply(step);
}

}  // namespace morph::tui::detail
