// SPDX-License-Identifier: Apache-2.0

#include "tui/region_widgets.hpp"

#include <algorithm>
#include <core/tui/Theme.hpp>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>

#include "tui/container_widgets.hpp"

namespace morph::tui::detail {

using ::core::tui::EventResult;

std::string CollapsibleImpl::heading() const { return (_open ? "▾ " : "▸ ") + _title; }

void CollapsibleImpl::setTitle(std::string_view title) { assign(_title, title); }

void CollapsibleImpl::setHeader(ui::Widget& header) {
    _header = &WidgetBase::of(header);
    syncChildren();
}

void CollapsibleImpl::setOpen(bool open) {
    if (!open && !completeEdit()) {
        return;
    }
    _open = open;
    syncChildren();
}

void CollapsibleImpl::childAttached(WidgetBase& child) { child.setStructuralVisible(_open || &child == _header); }

void CollapsibleImpl::childForgotten(WidgetBase& child) {
    if (&child == _header) {
        _header = nullptr;
    }
}

std::vector<WidgetBase*> CollapsibleImpl::body() const {
    std::vector<WidgetBase*> out;
    for (auto* child : children()) {
        if (child != _header) {
            out.push_back(child);
        }
    }
    return out;
}

// As a panel does: the focus inside a body that closes goes to the collapsible itself, without a handler running.
void CollapsibleImpl::syncChildren() {
    for (auto* child : children()) {
        child->setStructuralVisible(_open || child == _header);
    }
    auto& shared = context();
    auto const* const focused = shared.screen->focusedComponent();
    refresh();
    closeUnreachablePopups(shared);
    if (!_open && focused != nullptr && focused != &view() && isWithin(focused, view()) &&
        (_header == nullptr || !isWithin(focused, _header->view()))) {
        static_cast<void>(focusWidget(shared, focusable() ? this : nullptr));
    }
    followDialogs(shared);
}

::core::tui::Size CollapsibleImpl::measureNatural() const {
    int titleRow = displayWidth(heading());
    if (_header != nullptr && _header->shown()) {
        titleRow += 1 + requestedSize(*_header).width;
    }
    if (!_open) {
        return {.width = titleRow, .height = headRows()};
    }
    auto const inner = body();
    auto const content = stackNaturalSize(inner, ui::Axis::Vertical, 0);
    return {.width = std::max(titleRow, content.width), .height = headRows() + content.height};
}

// The title takes one row; a header field with a caption takes as many as it asks for.
int CollapsibleImpl::headRows() const {
    return _header != nullptr && _header->shown() ? std::max(1, requestedSize(*_header).height) : 1;
}

std::vector<::core::tui::Rect> CollapsibleImpl::childAreas(::core::tui::Size size) const {
    std::vector<::core::tui::Rect> areas(children().size());
    auto const inner = body();
    std::vector<::core::tui::Rect> bodyAreas;
    if (_open) {
        int const top = headRows();
        bodyAreas =
            stackAreas(inner, {.x = 0, .y = top, .width = size.width, .height = std::max(0, size.height - top)},
                       StackSpec{.axis = ui::Axis::Vertical});
    }
    std::size_t next = 0;
    std::size_t index = 0;
    for (auto const* const child : children()) {
        if (child == _header) {
            int const left = displayWidth(heading()) + 1;
            areas.at(index) = {.x = left, .y = 0, .width = std::max(0, size.width - left), .height = headRows()};
        } else if (next < bodyAreas.size()) {
            areas.at(index) = bodyAreas.at(next++);
        }
        ++index;
    }
    return areas;
}

void CollapsibleImpl::paint(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    canvas.putString(0, 0, heading(), hasFocus() ? theme.buttonFocused : theme.textBold);
    placeChildren(childAreas(canvas.size()));
}

// A key a focused child ignored bubbles up to this view; only the collapsible's own focus toggles it.
EventResult CollapsibleImpl::key(::core::tui::KeyEvent const& key) {
    if (!hasFocus() || !isActivation(key)) {
        return EventResult::Ignored;
    }
    activate();
    return EventResult::Handled;
}

// The user's request shows at once, and a binding that disagrees sets it back through setOpen.
void CollapsibleImpl::activate() {
    if (!actionable()) {
        return;
    }
    _open = !_open;
    syncChildren();
    bool const open = _open;
    auto const handler = _onToggle;
    if (handler) {
        handler(open);
    }
}

// Taking the focus may run a handler (a field elsewhere committing) that destroys this collapsible.
void CollapsibleImpl::click(::core::tui::Point cell) {
    if (cell.y == 0 && cell.x < displayWidth(heading()) && focusWidget(context(), this)) {
        activate();
    }
}

void SplitterImpl::setSizes(std::vector<int> const& sizes) { assign(_sizes, sizes); }

int SplitterImpl::along(::core::tui::Point cell) const noexcept {
    return _axis == ui::Axis::Horizontal ? cell.x : cell.y;
}

// The pane at @p index; a span has no checked access before C++26.
WidgetBase const* SplitterImpl::paneAt(std::size_t index) const { return shownPanes().at(index); }

// The bounds of a pane along the splitter's axis.
layout::Bounds SplitterImpl::boundsOfPane(WidgetBase const& pane) const {
    ui::LayoutHints const& hints = pane.layout();
    return _axis == ui::Axis::Horizontal ? layout::boundsOf(hints.minWidth, hints.maxWidth)
                                         : layout::boundsOf(hints.minHeight, hints.maxHeight);
}

std::vector<WidgetBase*> SplitterImpl::shownPanes() const {
    std::vector<WidgetBase*> panes;
    std::ranges::copy_if(children(), std::back_inserter(panes), [](WidgetBase const* pane) { return pane->shown(); });
    return panes;
}

std::vector<int> SplitterImpl::shownSizes() const {
    std::vector<int> sizes;
    if (_sizes.size() == children().size()) {
        for (auto const [pane, size] : std::views::zip(children(), _sizes)) {
            if (pane->shown()) {
                sizes.push_back(size);
            }
        }
    }
    return sizes;
}

// The sizes asked for, each at least a cell and within its pane's bounds, the last pane taking what is left or giving
// up what does not fit. Without sizes, or with a count other than the panes', each pane is placed by its own sizing
// along a horizontal splitter (content counts as a stretch of weight 1, a percent as a share of the whole width, the
// handles included) and equally along a vertical one, each within its bounds and at least a cell.
std::vector<int> SplitterImpl::layoutExtents(int total) const {
    auto const panes = shownPanes().size();
    if (panes == 0) {
        return {};
    }
    int const handles = static_cast<int>(panes) - 1;
    return shownSizes().empty() ? extentsBySizing(total) : extentsBySizes(std::max(0, total - handles));
}

// Each pane placed by its own sizing; @p total is the splitter's whole length, of which the handles take a cell each.
std::vector<int> SplitterImpl::extentsBySizing(int total) const {
    auto const shown = shownPanes();
    auto const panes = shown.size();
    int const room = std::max(0, total - (static_cast<int>(panes) - 1));
    std::vector<layout::Item> items;
    items.reserve(panes);
    std::vector<std::size_t> sharing;
    bool stretches = false;
    for (auto const* pane : shown) {
        ui::Sizing sizing = ui::Sizing::stretch(1);
        if (_axis == ui::Axis::Horizontal) {
            sizing = pane->layout().width;
            if (sizing.kind == ui::Sizing::Kind::Content) {
                sizing = ui::Sizing::stretch(1);
            } else if (sizing.kind == ui::Sizing::Kind::Percent) {
                sizing = ui::Sizing::fixed(std::max(1, static_cast<int>(std::int64_t{total} * sizing.amount / 100)));
            }
        }
        stretches = stretches || sizing.kind == ui::Sizing::Kind::Stretch;
        if (sizing.kind == ui::Sizing::Kind::Stretch) {
            sharing.push_back(items.size());
        }
        layout::Bounds const bounds = boundsOfPane(*pane);
        items.push_back(layout::Item{.sizing = sizing, .minimum = bounds.minimum, .maximum = bounds.maximum});
    }
    std::vector<int> extents = layout::distribute(items, layout::Track{.length = room, .gap = 0});
    evenOutShares(items, sharing, extents);
    for (int& extent : extents) {
        extent = std::max(1, extent);
    }
    // With no pane to stretch, the last takes what the others leave.
    if (int const spare = room - std::accumulate(extents.begin(), extents.end(), 0); !stretches && spare > 0) {
        extents.back() += spare;
    }
    return extents;
}

// Panes that share by an equal weight, and that no bound has moved, differ by the cells a division leaves over; the
// last takes them all.
void SplitterImpl::evenOutShares(std::vector<layout::Item> const& items, std::vector<std::size_t> const& sharing,
                                 std::vector<int>& extents) {
    if (sharing.size() <= 1) {
        return;
    }
    int least = extents.at(sharing.front());
    int most = least;
    for (std::size_t const index : sharing) {
        least = std::min(least, extents.at(index));
        most = std::max(most, extents.at(index));
    }
    bool const equalWeights = std::ranges::all_of(sharing, [&](std::size_t index) {
        layout::Item const& item = items.at(index);
        return item.sizing.amount == items.at(sharing.front()).sizing.amount && item.minimum == 0 &&
               item.maximum == std::numeric_limits<int>::max();
    });
    if (equalWeights && most - least <= 1) {
        int extra = 0;
        for (std::size_t const index : sharing) {
            extra += extents.at(index) - least;
            extents.at(index) = least;
        }
        extents.at(sharing.back()) += extra;
    }
}

// The sizes asked for, each within its pane's bounds, the last pane taking what is left.
std::vector<int> SplitterImpl::extentsBySizes(int room) const {
    auto const sizes = shownSizes();
    auto const panes = sizes.size();
    std::vector<int> extents(panes, 0);
    int used = 0;
    for (std::size_t index = 0; index + 1 < panes; ++index) {
        // Room is left for every pane after this one, a cell each.
        int const most = std::max(1, room - used - static_cast<int>(panes - 1 - index));
        layout::Bounds const bounds = boundsOfPane(*paneAt(index));
        int const low = std::min(bounds.minimum, most);
        extents.at(index) =
            std::clamp(std::clamp(sizes.at(index), 1, most), low, std::max(low, std::min(bounds.maximum, most)));
        used += extents.at(index);
    }
    int last = std::max(0, room - used);
    layout::Bounds const bounds = boundsOfPane(*paneAt(panes - 1));
    // What the last pane lacks of its minimum, or has past its maximum, the panes before it give or take, the nearest
    // first and each within its own bounds.
    for (std::size_t index = panes - 1; index-- > 0 && (last < bounds.minimum || last > bounds.maximum);) {
        layout::Bounds const own = boundsOfPane(*paneAt(index));
        int const spare = last < bounds.minimum
                              ? -std::clamp(extents.at(index) - std::max(1, own.minimum), 0, bounds.minimum - last)
                              : std::clamp(own.maximum - extents.at(index), 0, last - bounds.maximum);
        extents.at(index) += spare;
        last -= spare;
    }
    extents.back() = last;
    return extents;
}

::core::tui::Size SplitterImpl::measureNatural() const {
    auto const content = summedNaturalSize(children(), _axis, 1);
    auto const sizes = shownSizes();
    if (sizes.empty()) {
        return content;
    }
    int const along = std::accumulate(sizes.begin(), sizes.end(), 0) + static_cast<int>(sizes.size()) - 1;
    return _axis == ui::Axis::Horizontal ? ::core::tui::Size{.width = along, .height = content.height}
                                         : ::core::tui::Size{.width = content.width, .height = along};
}

std::vector<::core::tui::Rect> SplitterImpl::childAreas(::core::tui::Size size) const {
    bool const across = _axis == ui::Axis::Horizontal;
    _extents = layoutExtents(across ? size.width : size.height);
    std::vector<::core::tui::Rect> areas;
    areas.reserve(children().size());
    int start = 0;
    std::size_t shown = 0;
    for (auto const* pane : children()) {
        if (!pane->shown()) {
            areas.emplace_back();
            continue;
        }
        int const extent = _extents.at(shown++);
        areas.push_back(across ? ::core::tui::Rect{.x = start, .y = 0, .width = extent, .height = size.height}
                               : ::core::tui::Rect{.x = 0, .y = start, .width = size.width, .height = extent});
        start += extent + 1;
    }
    return areas;
}

void SplitterImpl::paint(::core::tui::Canvas& canvas) {
    auto const areas = childAreas(canvas.size());
    std::size_t const handles = _extents.empty() ? 0 : _extents.size() - 1;
    std::size_t const held = std::min(_handle, handles == 0 ? 0 : handles - 1);
    bool const across = _axis == ui::Axis::Horizontal;
    int handle = 0;
    for (std::size_t index = 0; index + 1 < _extents.size(); ++index) {
        handle += _extents.at(index);
        bool const marked = _dragging || (hasFocus() && index == held);
        auto const& style = marked ? canvas.theme().textAccent : canvas.theme().textMuted;
        if (across) {
            for (int row = 0; row < canvas.height(); ++row) {
                canvas.putString(row, handle, "│", style);
            }
        } else {
            for (int col = 0; col < canvas.width(); ++col) {
                canvas.putString(handle, col, "─", style);
            }
        }
        ++handle;
    }
    placeChildren(areas);
}

void SplitterImpl::pressAt(::core::tui::Point cell) {
    _dragging.reset();
    _moved = false;
    int start = 0;
    for (std::size_t index = 0; index + 1 < _extents.size(); ++index) {
        start += _extents.at(index);
        if (along(cell) == start) {
            _dragging = index;
            refresh();
            return;
        }
        ++start;
    }
}

// The handle follows the pointer, between the panes either side of it, each kept at least a cell.
void SplitterImpl::dragTo(::core::tui::Point cell) {
    if (!_dragging || *_dragging + 1 >= _extents.size()) {
        return;
    }
    auto const index = *_dragging;
    int before = 0;
    for (std::size_t pane = 0; pane < index; ++pane) {
        before += _extents.at(pane) + 1;
    }
    _moved = moveHandle(index, along(cell) - before) || _moved;
}

// The handle's arrows move it a cell, Home and End as far as it goes; with several, the arrows across choose one.
EventResult SplitterImpl::key(::core::tui::KeyEvent const& key) {
    bool const plain =
        ::core::tui::withoutLockKeys(key.modifiers) == ::core::tui::Modifier::None && key.codepoint == 0;
    if (!hasFocus() || !plain || _extents.size() < 2) {
        return EventResult::Ignored;
    }
    bool const across = _axis == ui::Axis::Horizontal;
    std::size_t const handles = _extents.size() - 1;
    _handle = std::min(_handle, handles - 1);
    int const now = _extents.at(_handle);
    std::optional<int> wanted;
    using ::core::tui::KeyCode;
    if (key.key == (across ? KeyCode::Left : KeyCode::Up)) {
        wanted = now - 1;
    } else if (key.key == (across ? KeyCode::Right : KeyCode::Down)) {
        wanted = now + 1;
    } else if (key.key == KeyCode::Home) {
        wanted = 0;
    } else if (key.key == KeyCode::End) {
        wanted = now + _extents.at(_handle + 1);
    } else if (key.key == (across ? KeyCode::Up : KeyCode::Left) && _handle > 0) {
        --_handle;
        refresh();
        return EventResult::Handled;
    } else if (key.key == (across ? KeyCode::Down : KeyCode::Right) && _handle + 1 < handles) {
        ++_handle;
        refresh();
        return EventResult::Handled;
    } else {
        return EventResult::Ignored;
    }
    if (moveHandle(_handle, *wanted) && _onResize) {
        // Copies: the handler may destroy this splitter.
        auto sizes = _sizes;
        auto const handler = _onResize;
        handler(std::move(sizes));
    }
    return EventResult::Handled;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a handle's place, then its new offset
bool SplitterImpl::moveHandle(std::size_t index, int wanted) {
    int const pair = _extents.at(index) + _extents.at(index + 1);
    // The handle stays where both panes keep their bounds; where those leave no room it does not move.
    layout::Bounds const lead = boundsOfPane(*paneAt(index));
    layout::Bounds const trail = boundsOfPane(*paneAt(index + 1));
    int const least =
        std::max({1, lead.minimum, trail.maximum == std::numeric_limits<int>::max() ? 1 : pair - trail.maximum});
    int const most = std::min({std::max(1, pair - 1), lead.maximum, pair - trail.minimum});
    if (least > most) {
        return false;
    }
    int const first = std::clamp(wanted, least, most);
    if (first == _extents.at(index)) {
        return false;
    }
    _extents.at(index) = first;
    _extents.at(index + 1) = pair - first;
    // A hidden pane keeps the size it was given, for when it is shown again; one that never had any takes what its
    // content asks for.
    for (std::size_t pane = _sizes.size(); pane < children().size(); ++pane) {
        auto const asked = requestedSize(*children()[pane]);
        _sizes.push_back(std::max(1, _axis == ui::Axis::Horizontal ? asked.width : asked.height));
    }
    _sizes.resize(children().size());
    std::size_t shown = 0;
    for (auto const [pane, size] : std::views::zip(children(), _sizes)) {
        if (pane->shown()) {
            size = _extents.at(shown++);
        }
    }
    refresh();
    return true;
}

bool SplitterImpl::pressEnded() {
    bool const moved = _dragging.has_value() && _moved;
    _dragging.reset();
    _moved = false;
    refresh();
    if (!moved) {
        return false;
    }
    auto sizes = _sizes;
    auto const handler = _onResize;
    if (handler) {
        handler(std::move(sizes));
    }
    return true;
}

namespace {

[[nodiscard]] char lowered(char letter) noexcept {
    return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
}

[[nodiscard]] bool endsWithIgnoringCase(std::string_view text, std::string_view suffix) noexcept {
    if (suffix.size() > text.size()) {
        return false;
    }
    auto const tail = text.substr(text.size() - suffix.size());
    return std::ranges::equal(tail, suffix, [](char left, char right) { return lowered(left) == lowered(right); });
}

[[nodiscard]] int hexValue(char digit) noexcept {
    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    char const lower = lowered(digit);
    return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

/// @p uri's path, its `%XX` escapes decoded, or @p uri itself when it is no `file://` URI.
[[nodiscard]] std::string fromFileUri(std::string uri) {
    constexpr std::string_view kScheme = "file://";
    if (!uri.starts_with(kScheme)) {
        return uri;
    }
    std::string_view rest = std::string_view{uri}.substr(kScheme.size());
    std::string path;
    if (auto const slash = rest.find('/'); slash != std::string_view::npos) {
        // Another machine's share is `//host/share/...`; this machine's own name is not part of the path.
        std::string_view const host = rest.substr(0, slash);
        if (!host.empty() && host != "localhost") {
            path = "//" + std::string{host};
        }
        rest = rest.substr(slash);
        bool const drive =
            rest.size() >= 3 && rest.at(2) == ':' && lowered(rest.at(1)) >= 'a' && lowered(rest.at(1)) <= 'z';
        if (path.empty() && drive) {
            rest.remove_prefix(1);  // `/C:/data` names a drive, which no slash comes before.
        }
    }
    for (std::size_t index = 0; index < rest.size(); ++index) {
        if (rest.at(index) == '%' && index + 2 < rest.size()) {
            int const high = hexValue(rest.at(index + 1));
            int const low = hexValue(rest.at(index + 2));
            if (high >= 0 && low >= 0) {
                path += static_cast<char>((high * 16) + low);
                index += 2;
                continue;
            }
        }
        path += rest.at(index);
    }
    return path;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one pass over the letters, whose quote, escape and path state every branch reads
std::vector<std::string> parsePastedPaths(std::string_view text) {
    std::vector<std::string> paths;
    std::string current;
    bool inPath = false;
    // A token that starts with a drive letter or `\\` is a Windows path, whose backslashes are separators.
    bool windows = false;
    // A quote means something only in a path that begins with one: elsewhere it is a letter of the name.
    bool quoted = false;
    char quote = 0;
    auto const blank = [](char letter) { return letter == ' ' || letter == '\t' || letter == '\n' || letter == '\r'; };
    for (std::size_t index = 0; index < text.size(); ++index) {
        char const letter = text.at(index);
        if (quote != 0) {
            if (letter == quote) {
                quote = 0;
            } else {
                current += letter;
            }
            continue;
        }
        char const next = index + 1 < text.size() ? text.at(index + 1) : '\0';
        if (!inPath && !blank(letter)) {
            bool const drive = ((letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z')) && next == ':';
            windows = drive || (letter == '\\' && next == '\\');
            quoted = letter == '\'' || letter == '"';
        }
        // A backslash escapes only what a shell would have to escape in a path: a blank, a quote or a backslash.
        bool const escapes = !windows && (blank(next) || next == '\'' || next == '"' || next == '\\');
        if (quoted && (letter == '\'' || letter == '"')) {
            quote = letter;
            inPath = true;
        } else if (letter == '\\' && escapes) {
            current += text.at(++index);
            inPath = true;
        } else if (blank(letter)) {
            if (inPath) {
                paths.push_back(fromFileUri(std::move(current)));
                current.clear();
                inPath = false;
            }
        } else {
            current += letter;
            inPath = true;
        }
    }
    if (inPath) {
        paths.push_back(fromFileUri(std::move(current)));
    }
    return paths;
}

::core::tui::Size DropZoneImpl::measureNatural() const {
    auto const inner = stackNaturalSize(children(), ui::Axis::Vertical, 0);
    int const width = children().empty() ? displayWidth("Drop files here") : inner.width;
    int const height = children().empty() ? 1 : inner.height;
    return {.width = width + 2, .height = height + 2};
}

std::vector<::core::tui::Rect> DropZoneImpl::childAreas(::core::tui::Size size) const {
    return stackAreas(children(),
                      {.x = 1, .y = 1, .width = std::max(0, size.width - 2), .height = std::max(0, size.height - 2)},
                      StackSpec{.axis = ui::Axis::Vertical});
}

void DropZoneImpl::paint(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    auto const& style = hasFocus() ? theme.textAccent : theme.textMuted;
    canvas.drawBox(canvas.area(), ::core::tui::BorderStyle::Dashed, style);
    if (children().empty() && canvas.height() > 2) {
        canvas.putString(1, 1, "Drop files here", theme.textMuted);
    }
    placeChildren(childAreas(canvas.size()));
}

EventResult DropZoneImpl::paste(std::string_view text) {
    if (!hasFocus()) {
        return EventResult::Ignored;
    }
    drop(parsePastedPaths(text));
    return EventResult::Handled;
}

bool DropZoneImpl::takes(std::string_view path) const {
    return _accept.empty() || std::ranges::any_of(_accept, [path](std::string const& extension) {
               return endsWithIgnoringCase(path, extension);
           });
}

void DropZoneImpl::drop(std::vector<std::string> paths) {
    if (paths.empty() || !actionable() || (paths.size() > 1 && !_multiple) ||
        !std::ranges::all_of(paths, [this](std::string const& path) { return takes(path); })) {
        return;
    }
    auto const handler = _onDrop;
    if (handler) {
        handler(std::move(paths));
    }
}

// ── Page ──────────────────────────────────────────────────────────────────

namespace {

constexpr ui::CellPitch kPitch{.columns = 10, .rows = 6};

}  // namespace

int PageRegionImpl::contentRows() const { return stackNaturalSize(children(), ui::Axis::Vertical, 0).height; }

::core::tui::Size PageRegionImpl::measureNatural() const {
    return stackNaturalSize(children(), ui::Axis::Vertical, 0);
}

std::vector<::core::tui::Rect> PageRegionImpl::childAreas(::core::tui::Size size) const {
    return stackAreas(children(), {.x = 0, .y = 0, .width = size.width, .height = size.height},
                      StackSpec{.axis = ui::Axis::Vertical});
}

namespace {

/// The `…` in the corner of a region whose content does not fit. A component of its own, above the region's children,
/// as they are drawn after the region itself. It takes no press.
class CutMark final : public ::core::tui::Component {
public:
    void render(::core::tui::Canvas& canvas) override { canvas.putString(0, 0, "…", canvas.theme().textMuted); }
};

}  // namespace

PageRegionImpl::PageRegionImpl(Context& context, ui::RegionGeometry const& geometry)
    : TuiContainer{context}, _geometry{geometry}, _mark{std::make_unique<CutMark>()} {
    adopt(makeView(*this));
    _mark->setZIndex(1);
    view().addChild(*_mark);
}

void PageRegionImpl::paint(::core::tui::Canvas& canvas) {
    placeChildren(childAreas(canvas.size()));
    bool const marked = _overflow && canvas.height() > 0 && canvas.width() > 0;
    _mark->setArea(marked
                       ? ::core::tui::Rect{.x = canvas.width() - 1, .y = canvas.height() - 1, .width = 1, .height = 1}
                       : ::core::tui::Rect{});
}

std::vector<PageImpl::Placed> PageImpl::place() const {
    std::vector<PageImpl::Placed> placed;
    int const sheetRows = ui::rowsOf(_geometry.height, kPitch);
    for (WidgetBase const* const child : children()) {
        auto const* const region = dynamic_cast<PageRegionImpl const*>(child);
        if (region == nullptr) {
            placed.push_back({});
            continue;
        }
        ui::RegionGeometry const& geometry = region->geometry();
        int const rows = region->contentRows();
        ui::Mm const content = ui::Mm{static_cast<double>(rows) * 25.4 / kPitch.rows};
        ui::RegionSpec const spec{.geometry = geometry, .contentHeight = content};
        ui::RegionLayout const layout = ui::layoutPage(_geometry, std::span{&spec, 1}, std::nullopt).regions.front();
        ui::CellRect const cells = geometry.height ? ui::toCells(layout.rect, kPitch)
                                                   : ui::toCells(layout.rect, geometry.anchor, kPitch, rows);
        bool const overflow =
            geometry.height ? rows > cells.height : cells.row < 0 || cells.row + cells.height > sheetRows;
        placed.push_back({.area = {.x = cells.column, .y = cells.row, .width = cells.width, .height = cells.height},
                          .overflow = overflow});
    }
    return placed;
}

int PageImpl::frameWidth() const { return ui::columnsOf(_geometry.width, kPitch) + 2; }

::core::tui::Size PageImpl::measureNatural() const {
    return {.width = frameWidth(), .height = ui::rowsOf(_geometry.height, kPitch) + 2};
}

std::vector<::core::tui::Rect> PageImpl::childAreas(::core::tui::Size size) const {
    static_cast<void>(size);
    std::vector<::core::tui::Rect> areas;
    for (Placed const& placed : place()) {
        areas.push_back(placed.area.empty() ? placed.area : placed.area.offset(1 - _pan, 1));
    }
    return areas;
}

// A page not drawn yet has no width to be too narrow by: it takes the focus once a frame finds it scrolls.
bool PageImpl::wantsFocus() const {
    return _viewport > 0 && _viewport < frameWidth() && ScrollViewport::wantsFocus(*this);
}

void PageImpl::followFocus(::core::tui::Size viewport) {
    auto const* const focused = context().screen->focusedComponent();
    bool const inside = focused != nullptr && focused != &view() && isWithin(focused, view());
    if (!inside) {
        _followed = nullptr;
        return;
    }
    std::vector<WidgetBase const*> chain;
    for (auto const* widget = context().ownerOf(focused); widget != nullptr; widget = widget->container()) {
        chain.push_back(widget);
        if (widget->container() == this) {
            break;
        }
    }
    if (chain.empty() || chain.back()->container() != this) {
        return;
    }
    auto const areas = childAreas(viewport);
    auto const found = std::ranges::find(children(), chain.back());
    if (found == children().end()) {
        return;
    }
    // The region's cells at pan 0, then down to the focused widget as the containers between place it.
    auto area = areas.at(static_cast<std::size_t>(std::distance(children().begin(), found))).offset(_pan, 0);
    for (auto const [inner, outer] :
         std::views::zip(chain | std::views::reverse | std::views::drop(1), chain | std::views::reverse)) {
        auto const* const container = dynamic_cast<ContainerBase const*>(outer);
        if (container == nullptr || area.empty()) {
            break;
        }
        auto const within = container->childAreas(area.size());
        auto const at = std::ranges::find(container->children(), inner);
        if (at == container->children().end() || within.size() != container->children().size()) {
            break;
        }
        auto const slot = within.at(static_cast<std::size_t>(std::distance(container->children().begin(), at)));
        auto const placed = slot.offset(area.x, area.y).intersect(area);
        if (slot.empty() || placed.empty()) {
            break;
        }
        area = placed;
    }
    if (area.empty() || (focused == _followed && area == _followedArea)) {
        return;
    }
    _followed = focused;
    _followedArea = area;
    // Columns of the sheet, which sits one cell right of the frame's edge.
    int const first = area.x;
    int const last = first + area.width;
    int const room = std::max(1, viewport.width);
    if (last > _pan + room) {
        _pan = last - room;
    }
    _pan = std::min(_pan, first);
}

void PageImpl::paint(::core::tui::Canvas& canvas) {
    _viewport = canvas.size().width;
    int const maxPan = std::max(0, frameWidth() - _viewport);
    followFocus(canvas.size());
    _pan = std::clamp(_pan, 0, maxPan);
    auto const natural = naturalSize();
    auto const& theme = canvas.theme();
    // The frame is the sheet's: it moves with the pan, and a side that has panned out of view is not drawn.
    auto const& frame = hasFocus() ? theme.textAccent : theme.textMuted;
    auto const put = [&](int column, int row, std::string_view glyph) {
        if (column >= 0 && column < canvas.size().width && row < canvas.size().height) {
            canvas.putString(row, column, glyph, frame);
        }
    };
    int const last = natural.width - 1;
    int const bottom = natural.height - 1;
    for (int column = 1; column < last; ++column) {
        put(column - _pan, 0, "─");
        put(column - _pan, bottom, "─");
    }
    for (int row = 1; row < bottom; ++row) {
        put(-_pan, row, "│");
        put(last - _pan, row, "│");
    }
    put(-_pan, 0, "┌");
    put(last - _pan, 0, "┐");
    put(-_pan, bottom, "└");
    put(last - _pan, bottom, "┘");
    std::vector<Placed> const placed = place();
    std::size_t index = 0;
    for (WidgetBase* const child : children()) {
        if (auto* const region = dynamic_cast<PageRegionImpl*>(child)) {
            region->setOverflow(placed.at(index).overflow);
        }
        ++index;
    }
    placeChildren(childAreas(canvas.size()));
}

::core::tui::EventResult PageImpl::key(::core::tui::KeyEvent const& key) {
    using ::core::tui::KeyCode;
    if (::core::tui::withoutLockKeys(key.modifiers) != ::core::tui::Modifier::None) {
        return ::core::tui::EventResult::Ignored;
    }
    int const maxPan = std::max(0, frameWidth() - _viewport);
    int target = _pan;
    if (key.key == KeyCode::Left) {
        target = _pan - 1;
    } else if (key.key == KeyCode::Right) {
        target = _pan + 1;
    } else if (key.key == KeyCode::Home) {
        target = 0;
    } else if (key.key == KeyCode::End) {
        target = maxPan;
    }
    target = std::clamp(target, 0, maxPan);
    if (target == _pan) {
        return ::core::tui::EventResult::Ignored;
    }
    _pan = target;
    refresh();
    return ::core::tui::EventResult::Handled;
}

}  // namespace morph::tui::detail
