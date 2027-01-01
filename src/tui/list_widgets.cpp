// SPDX-License-Identifier: Apache-2.0

#include "tui/list_widgets.hpp"

#include <algorithm>
#include <array>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/Theme.hpp>
#include <cstdint>
#include <iterator>
#include <morph/ui/theme.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "tui/chord.hpp"
#include "tui/drag.hpp"

namespace morph::tui::detail {

using ::core::tui::EventResult;
using ::core::tui::KeyCode;

namespace {

bool isPlain(::core::tui::KeyEvent const& key) noexcept {
    return ::core::tui::withoutLockKeys(key.modifiers) == ::core::tui::Modifier::None;
}

/// Whether @p key is the special key @p code, not a typed character whose codepoint has the same value.
bool isKey(::core::tui::KeyEvent const& key, KeyCode code) noexcept { return key.codepoint == 0 && key.key == code; }

std::optional<std::size_t> indexOf(std::vector<ui::SelectOption> const& options, std::optional<ui::Key> const& key) {
    if (!key) {
        return std::nullopt;
    }
    auto const found =
        std::ranges::find_if(options, [&key](ui::SelectOption const& option) { return option.key == *key; });
    if (found == options.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(std::distance(options.begin(), found));
}

std::string labelOf(std::vector<ui::SelectOption> const& options, std::optional<ui::Key> const& key) {
    auto const index = indexOf(options, key);
    return index ? options.at(*index).label : std::string{};
}

int widestLabel(std::vector<ui::SelectOption> const& options) {
    int widest = 0;
    for (auto const& option : options) {
        widest = std::max(widest, displayWidth(option.label));
    }
    return widest;
}

/// Replaces the rows of @p list, keeping the highlight on the row it was on, or on the last row when that is gone:
/// core::tui::List::setItems puts it back on the first.
void replaceRows(::core::tui::List& list, std::vector<::core::tui::ListItem> rows) {
    auto const highlight = list.selectedIndex();
    auto const count = rows.size();
    list.setItems(std::move(rows));
    if (count > 0) {
        list.setSelectedIndex(std::min(highlight, count - 1));
    }
}

/// The part of a list a widget shows: `rows` rows, from item `top` on.
struct RowWindow {
    std::size_t top = 0;  ///< The first item shown.
    int rows = 0;         ///< How many rows there are.
};

/// The first item of @p list to show in @p window's rows, as near its first item as keeps the highlighted one in view.
std::size_t scrolledTop(::core::tui::List const& list, RowWindow window) {
    auto const count = list.size();
    auto const highlight = list.selectedIndex();
    auto const shown = static_cast<std::size_t>(std::max(window.rows, 1));
    if (count <= shown) {
        return 0;
    }
    auto const first = std::min(window.top, count - shown);
    if (highlight < first) {
        return highlight;
    }
    if (highlight >= first + shown) {
        return highlight - shown + 1;
    }
    return first;
}

/// How `paintRows` draws a list.
struct RowsLook {
    bool reachable = true;  ///< Whether the user can reach the list; every row is muted when not.
    bool focused = false;   ///< Whether the list has the focus, which shows its highlighted row as selected.
};

::core::tui::Style const& rowStyle(::core::tui::Theme const& theme, RowsLook look, bool highlighted) {
    if (!look.reachable) {
        return theme.listItemDisabled;
    }
    return highlighted && look.focused ? theme.listItemSelected : theme.listItem;
}

/// The `filterText` of a menu's separator row, which `paintRows` draws as a line; no label can be it, since a label
/// is never filtered by it.
constexpr std::string_view kSeparatorRow = "\x1f-separator";

/// Draws the items of @p list from item @p top on, one per row, `▶ ` before the highlighted item and two blanks before
/// the others, and an item's description after its label, muted. A separator row is a line across the list.
/// core::tui::List draws rows too, but it shortens a label by its bytes, which cuts off a label that would fit and can
/// cut a character in two.
void paintRows(::core::tui::List const& list, std::size_t top, RowsLook look, ::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    auto const& items = list.items();
    auto const highlight = list.selectedIndex();
    for (int row = 0; row < canvas.height(); ++row) {
        auto const index = top + static_cast<std::size_t>(row);
        if (index >= items.size()) {
            return;
        }
        auto const& item = items.at(index);
        if (item.filterText == kSeparatorRow) {
            for (int column = 0; column < canvas.width(); ++column) {
                canvas.put(row, column, "─", theme.listItemDisabled);
            }
            continue;
        }
        bool const highlighted = index == highlight;
        auto const& style = item.enabled ? rowStyle(theme, look, highlighted) : theme.listItemDisabled;
        canvas.fill({.x = 0, .y = row, .width = canvas.width(), .height = 1}, ' ', style);
        int const marker = canvas.putString(row, 0, highlighted ? "▶ " : "  ", style);
        int const labelEnd = marker + canvas.putString(row, marker, item.label, style);
        if (!item.description.empty()) {
            canvas.putString(row, labelEnd + 2, item.description, theme.textMuted);
        }
    }
}

/// The plain list view (see `makeListView`).
class ListView final : public Hosted<::core::tui::List> {
public:
    ListView(WidgetBase& owner, ListOwner& lists) : Hosted{owner}, _lists{&lists} {}

    /// A list view has no children, so unlike a root View it has no drawn bounds below it to forget.
    void render(::core::tui::Canvas& canvas) override { owner().render(canvas); }

    /// A key the owner takes may end in a handler that destroys the owner and this view with it, so nothing is
    /// touched after that call.
    [[nodiscard]] EventResult onEvent(::core::tui::InputEvent const& event) override {
        if (escapeEndsDrag(owner().context(), event)) {
            return EventResult::Handled;
        }
        if (auto const* mouse = std::get_if<::core::tui::MouseEvent>(&event)) {
            return owner().pointer(*mouse);
        }
        if (!owner().actionable() || owner().blockedByDialog()) {
            return EventResult::Ignored;
        }
        if (auto const* key = std::get_if<::core::tui::KeyEvent>(&event)) {
            // The widget's own chords come before the list's keys, so a chord it declares takes that key from it.
            if (EventResult const result = owner().chord(*key); result != EventResult::Ignored) {
                return result;
            }
            if (!isActivation(*key)) {
                if (EventResult const result = owner().spotlightChord(*key); result != EventResult::Ignored) {
                    return result;
                }
            }
            EventResult const own = ownKey(*key, event);
            return own != EventResult::Ignored || isActivation(*key) ? own : owner().targetChord(*key);
        }
        return List::onEvent(event);
    }

private:
    /// What the list itself does with @p key. A key with a modifier is a chord of what is around the list: List would
    /// take an arrow or Enter whatever is held with it.
    [[nodiscard]] EventResult ownKey(::core::tui::KeyEvent const& key, ::core::tui::InputEvent const& event) {
        if (isKey(key, KeyCode::Tab) || isKey(key, KeyCode::Escape)) {
            return EventResult::Ignored;
        }
        if (auto const handled = _lists->listKey(key)) {
            return *handled;
        }
        return isPlain(key) ? List::onEvent(event) : EventResult::Ignored;
    }

    ListOwner* _lists;
};

}  // namespace

std::unique_ptr<::core::tui::List> makeListView(WidgetBase& owner, ListOwner& lists) {
    return std::make_unique<ListView>(owner, lists);
}

// The highlight stays on its option, by key, while that is still offered.
void RadioSelectImpl::setOptions(std::vector<ui::SelectOption> const& options) {
    auto const row = _list->selectedIndex();
    auto const highlighted = row < _options.size() ? std::optional{_options.at(row).key} : std::nullopt;
    _options = options;
    rebuild();
    if (auto const index = indexOf(_options, highlighted)) {
        _list->setSelectedIndex(*index);
    }
}

void RadioSelectImpl::setSelected(std::optional<ui::Key> const& selected) {
    _selected = selected;
    rebuild();
    if (auto const index = indexOf(_options, _selected)) {
        _list->setSelectedIndex(*index);
    }
}

void RadioSelectImpl::setOnSelect(std::function<void(ui::Key)> onSelect) { _onSelect = std::move(onSelect); }

::core::tui::Size RadioSelectImpl::controlSize() const {
    // "▶ " or "  ", then "(•) " or "( ) ", then the label.
    return withCaption(
        {.width = widestLabel(_options) + 6 + marksWidth(), .height = std::max(1, static_cast<int>(_options.size()))});
}

std::string RadioSelectImpl::probeText() const { return labelOf(_options, _selected); }

void RadioSelectImpl::paintControl(::core::tui::Canvas& canvas) {
    auto rows = paintCaption(canvas);
    _top = scrolledTop(*_list, {.top = _top, .rows = rows.height()});
    paintRows(*_list, _top, {.reachable = actionable(), .focused = hasFocus()}, rows);
    paintMarks(rows);
}

void RadioSelectImpl::activate() { choose(_list->selectedIndex()); }

void RadioSelectImpl::click(::core::tui::Point cell) {
    int const row = cell.y - captionRows();
    if (row < 0) {
        return;
    }
    auto const index = _top + static_cast<std::size_t>(row);
    if (index < _options.size()) {
        _list->setSelectedIndex(index);
        choose(index);
    }
}

std::optional<EventResult> RadioSelectImpl::listKey(::core::tui::KeyEvent const& key) {
    if (!isActivation(key)) {
        return std::nullopt;
    }
    activate();
    return EventResult::Handled;
}

void RadioSelectImpl::rebuild() {
    std::vector<::core::tui::ListItem> rows;
    rows.reserve(_options.size());
    for (auto const& option : _options) {
        rows.push_back(::core::tui::ListItem{.label = (_selected == option.key ? "(•) " : "( ) ") + option.label});
    }
    replaceRows(*_list, std::move(rows));
    refresh();
}

// Optimistic, like the other choosers: the option is marked at once, and a binding that disagrees sets it back.
void RadioSelectImpl::choose(std::size_t index) {
    if (index >= _options.size() || !actionable() || readOnly()) {
        return;
    }
    auto picked = _options.at(index).key;
    _selected = picked;
    rebuild();
    auto const handler = _onSelect;
    if (handler) {
        handler(std::move(picked));
    }
}

// ── Overlay list ──────────────────────────────────────────────────────────

/// An `OverlayList`'s list. It has no parent, so the keys it leaves go no further.
class OverlayList::View final : public ::core::tui::List {
public:
    explicit View(OverlayList& host) : _host{&host} {}

    void render(::core::tui::Canvas& canvas) override {
        blankCutCells(canvas.buffer(), canvas.area());
        int const head = _host->headRows();
        ::core::tui::Canvas rows = canvas.subcanvas(
            {.x = 0, .y = head, .width = canvas.width(), .height = std::max(0, canvas.height() - head)});
        _host->_top = scrolledTop(*this, {.top = _host->_top, .rows = rows.height()});
        paintRows(*this, _host->_top, {.reachable = true, .focused = true}, rows);
        for (int line = 0; line < rows.height(); ++line) {
            std::size_t const index = _host->_top + static_cast<std::size_t>(line);
            if (index >= size()) {
                break;
            }
            ::core::tui::Canvas row = rows.subcanvas({.x = 0, .y = line, .width = rows.width(), .height = 1});
            static_cast<void>(_host->_client->overlayPaint(index, index == selectedIndex(), row));
        }
        if (auto const searched = _host->_client->overlaySearch()) {
            paintSearch(*searched, canvas);
        }
    }

    [[nodiscard]] ::core::tui::Size preferredSize() const override {
        return {.width = _host->_client->overlayWidth(), .height = _host->_rows};
    }

    [[nodiscard]] bool visible() const noexcept override { return List::visible() && _host->usable(); }

    /// Picking may end in a handler that destroys the owner and this list with it, so nothing is touched after it.
    [[nodiscard]] EventResult onEvent(::core::tui::InputEvent const& event) override {
        auto* const host = _host;
        if (escapeEndsDrag(host->_owner->context(), event)) {
            return EventResult::Handled;
        }
        if (!host->usable()) {
            host->close();
            return EventResult::Ignored;
        }
        if (auto const* mouse = std::get_if<::core::tui::MouseEvent>(&event)) {
            return pointer(*mouse);
        }
        if (auto const* paste = std::get_if<::core::tui::PasteEvent>(&event);
            paste != nullptr && host->_client->overlaySearch()) {
            host->_client->overlayPaste(paste->text);
            return EventResult::Handled;
        }
        if (auto const* key = std::get_if<::core::tui::KeyEvent>(&event)) {
            bool const typesSpace = typedCodepoint(*key) == U' ' && host->_client->overlaySearch().has_value();
            if (isActivation(*key) && !typesSpace) {
                host->_client->overlayPick(selectedIndex());
                return EventResult::Handled;
            }
            if (isKey(*key, KeyCode::Escape)) {
                host->close();
                return EventResult::Handled;
            }
            if (isKey(*key, KeyCode::Tab)) {
                host->close();
                return EventResult::Ignored;
            }
            if (auto const handled = host->_client->overlayKey(*key, selectedIndex())) {
                return *handled;
            }
        }
        return List::onEvent(event);
    }

    /// The focus left for another place, which took it: the list closes and leaves the focus there.
    void onBlur() override {
        _host->_closedByPress = _host->_owner->context().pressed == _host->_owner;
        _host->close();
    }

private:
    // The search line: `/ `, then the end of the text that fits, and the cursor after it.
    static void paintSearch(std::string_view searched, ::core::tui::Canvas& canvas) {
        auto const& theme = canvas.theme();
        canvas.fill({.x = 0, .y = 0, .width = canvas.width(), .height = 1}, ' ', theme.inputFocused);
        int const start = canvas.putString(0, 0, "/ ", theme.textMuted);
        std::string_view shown = searched;
        while (!shown.empty() && displayWidth(shown) > canvas.width() - start - 1) {
            shown.remove_prefix(1);
            while (!shown.empty() && (static_cast<unsigned char>(shown.front()) & 0xC0U) == 0x80U) {
                shown.remove_prefix(1);
            }
        }
        canvas.setCursor(0, start + canvas.putString(0, start, shown, theme.inputFocused));
    }

    // A press here ends a gesture elsewhere whose release never arrived; the release of a left press that started
    // here picks the row under it.
    [[nodiscard]] EventResult pointer(::core::tui::MouseEvent const& mouse) {
        using Type = ::core::tui::MouseEvent::Type;
        if (mouse.type == Type::ScrollUp || mouse.type == Type::ScrollDown) {
            if (_host->_client->overlayWheel(mouse.type == Type::ScrollDown)) {
                return EventResult::Handled;
            }
            if (mouse.type == Type::ScrollUp) {
                selectPrevious();
            } else {
                selectNext();
            }
            invalidate();
            return EventResult::Handled;
        }
        if (mouse.type == Type::Press) {
            _host->_owner->context().endPress();
            _pressed = mouse.button == 0;
            return EventResult::Handled;
        }
        if (mouse.type != Type::Release || !std::exchange(_pressed, false)) {
            return EventResult::Handled;
        }
        auto const bounds = screenBounds();
        ::core::tui::Point const cell{.x = mouse.x - 1, .y = mouse.y - 1};
        int const head = _host->headRows();
        if (cell.x >= 0 && cell.y >= head && cell.x < bounds.width && cell.y < bounds.height) {
            _host->_client->overlayPick(_host->_top + static_cast<std::size_t>(cell.y - head));
        }
        return EventResult::Handled;
    }

    OverlayList* _host;
    bool _pressed = false;
};

OverlayList::OverlayList(WidgetBase& owner, OverlayListClient& client)
    : _owner{&owner}, _client{&client}, _list{std::make_unique<View>(*this)} {}

OverlayList::~OverlayList() {
    if (!_open) {
        return;
    }
    _open = false;
    auto& context = _owner->context();
    std::erase(context.popups, _owner);
    if (context.screen->focusedComponent() == _list.get()) {
        static_cast<void>(focusWidget(context, nullptr));
    }
    context.screen->hideOverlay(*_list);
}

// The list takes the focus last: the focus leaving its old place may run a handler, which may destroy the owner.
bool OverlayList::open(::core::tui::Rect anchor) {
    if (_open) {
        return false;
    }
    _top = 0;
    auto const where = placement(anchor);
    if (where.rows <= headRows()) {
        return false;
    }
    _rows = where.rows;
    _at = where.origin;
    _open = true;
    auto& context = _owner->context();
    context.popups.push_back(_owner);
    context.screen->showOverlay(*_list, where.origin);
    _owner->refresh();
    return focusPopup(context, *_owner, *_list);
}

// Nothing here runs a handler: the focus going back to the owner leaves only the list, whose blur ends here at once.
void OverlayList::close() {
    if (!_open) {
        return;
    }
    _open = false;
    _client->overlayClosed();
    auto& context = _owner->context();
    std::erase(context.popups, _owner);
    auto& screen = *context.screen;
    bool const hadFocus = screen.focusedComponent() == _list.get();
    screen.hideOverlay(*_list);
    _owner->refresh();
    if (hadFocus) {
        static_cast<void>(focusWidget(context, _owner->view().screen() != nullptr ? _owner : nullptr));
    }
}

void OverlayList::place(::core::tui::Rect anchor, bool fromTop) {
    if (fromTop) {
        _top = 0;
    }
    auto& screen = *_owner->context().screen;
    auto const where = placement(anchor);
    _rows = where.rows;
    if (where.origin != _at || !screen.isOverlayVisible(*_list)) {
        _at = where.origin;
        screen.showOverlay(*_list, where.origin);
    }
}

bool OverlayList::usable() const { return _owner->actionable() && _client->overlayAnchored() && _rows > headRows(); }

namespace {

// The column a popup @p width wide opens at under a control spanning @p control: at the control's start when it fits
// in @p viewport, else ending at the control's end, and always inside @p viewport.
int popupColumn(::core::tui::Rect control, ::core::tui::Rect viewport, int width) {
    int const last = viewport.x + viewport.width;
    int const column = control.x + width <= last ? control.x : control.x + control.width - width;
    return std::max(viewport.x, std::min(column, last - width));
}

}  // namespace

OverlayList::Placement OverlayList::placement(::core::tui::Rect anchor) const {
    auto const viewport = _owner->context().screen->viewportArea();
    int const count = static_cast<int>(_list->items().size()) + headRows();
    int const below = std::max(0, viewport.y + viewport.height - (anchor.y + anchor.height));
    int const above = std::max(0, anchor.y - viewport.y);
    int const width = _client->overlayWidth();
    Placement where{.origin = {.x = popupColumn(anchor, viewport, width), .y = anchor.y + anchor.height},
                    .rows = std::min(count, below)};
    if (below < count && above > below) {
        where.rows = std::min(count, above);
        where.origin.y = anchor.y - where.rows;
    }
    return where;
}

// ── Segmented ─────────────────────────────────────────────────────────────

namespace {

// A segment's text: its label padded by a space on each side.
std::string segmentText(ui::SelectOption const& option) { return " " + option.label + " "; }

}  // namespace

void SegmentedSelectImpl::setOptions(std::vector<ui::SelectOption> const& options) { assign(_options, options); }

void SegmentedSelectImpl::setSelected(std::optional<ui::Key> const& selected) { assign(_selected, selected); }

::core::tui::Size SegmentedSelectImpl::controlSize() const {
    int width = 0;
    for (ui::SelectOption const& option : _options) {
        width += displayWidth(segmentText(option)) + (width == 0 ? 0 : 1);
    }
    return withCaption({.width = width, .height = 1});
}

std::string SegmentedSelectImpl::probeText() const { return labelOf(_options, _selected); }

void SegmentedSelectImpl::paintControl(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    auto control = paintCaption(canvas);
    auto const marked = indexOf(_options, _selected);
    int column = 0;
    for (std::size_t index = 0; index < _options.size(); ++index) {
        if (index > 0) {
            column += control.putString(0, column, "│", theme.textMuted);
        }
        ::core::tui::Style style = theme.textNormal;
        if (!actionable()) {
            style = theme.textMuted;
        } else if (marked == index) {
            style = hasFocus() ? theme.buttonFocused : theme.listItemSelected;
        } else if (!marked && hasFocus()) {
            style = theme.textAccent;
        }
        column += control.putString(0, column, segmentText(_options.at(index)), style);
    }
    paintMarks(control);
}

EventResult SegmentedSelectImpl::key(::core::tui::KeyEvent const& key) {
    if (!isPlain(key) || (!isKey(key, KeyCode::Left) && !isKey(key, KeyCode::Right))) {
        return EventResult::Ignored;
    }
    auto const marked = indexOf(_options, _selected);
    bool const left = isKey(key, KeyCode::Left);
    // With no option marked, the keys enter at either end.
    if (!marked) {
        if (_options.empty()) {
            return EventResult::Ignored;
        }
        choose(left ? _options.size() - 1 : 0);
        return EventResult::Handled;
    }
    if ((left && *marked > 0) || (!left && *marked + 1 < _options.size())) {
        choose(left ? *marked - 1 : *marked + 1);
    }
    return EventResult::Handled;
}

void SegmentedSelectImpl::click(::core::tui::Point cell) {
    int const top = captionRows();
    if (cell.y != top) {
        return;
    }
    int column = 0;
    for (std::size_t index = 0; index < _options.size(); ++index) {
        int const width = displayWidth(segmentText(_options.at(index)));
        if (cell.x >= column && cell.x < column + width) {
            choose(index);
            return;
        }
        column += width + 1;
    }
}

// Optimistic, like the other choosers: the segment shows the choice at once.
void SegmentedSelectImpl::choose(std::size_t index) {
    if (index >= _options.size() || !actionable() || readOnly()) {
        return;
    }
    auto picked = _options.at(index).key;
    _selected = picked;
    refresh();
    auto const handler = _onSelect;
    if (handler) {
        handler(std::move(picked));
    }
}

void DropdownSelectImpl::setOptions(std::vector<ui::SelectOption> const& options) {
    if (_popup.isOpen()) {
        // The open list's highlight stays on its option, wherever the new options have it.
        _list.highlight(_popup.rows().selectedIndex());
    }
    _list.setOptions(options);
    if (_popup.isOpen() && options.empty() && !overlaySearch()) {
        _popup.close();
    } else if (_popup.isOpen()) {
        fillPopup();
    }
    refresh();
}

void DropdownSelectImpl::setSelected(std::optional<ui::Key> const& selected) {
    _list.setChosen(selected ? std::vector{*selected} : std::vector<ui::Key>{});
    if (_popup.isOpen() && selected) {
        auto const& rows = _list.rows();
        auto const row = std::ranges::find_if(rows, [&](ui::SelectRow const& each) {
            return !each.heading && _list.options().at(each.option).key == *selected;
        });
        if (row != rows.end()) {
            _list.highlight(static_cast<std::size_t>(std::distance(rows.begin(), row)));
            fillPopup();
        }
    }
    refresh();
}

void DropdownSelectImpl::setSearch(ui::SelectSearch search) {
    _list.setSearch(search);
    refresh();
}

void DropdownSelectImpl::setOnSearch(std::function<void(std::string)> onSearch) { _onSearch = std::move(onSearch); }

void DropdownSelectImpl::setChosenLabels(std::vector<std::string> const& labels) {
    _list.setChosenLabels(labels);
    refresh();
}

void DropdownSelectImpl::setMultiple(bool multiple) {
    _list.setMultiple(multiple);
    refresh();
}

void DropdownSelectImpl::setChosen(std::vector<ui::Key> const& keys) {
    _list.setChosen(keys);
    refresh();
}

void DropdownSelectImpl::setOnChosen(std::function<void(std::vector<ui::Key>)> onChosen) {
    _onChosen = std::move(onChosen);
}

void DropdownSelectImpl::setOnSelect(std::function<void(ui::Key)> onSelect) { _onSelect = std::move(onSelect); }

void DropdownSelectImpl::setOnOpen(ui::Action onOpen) { _onOpen = std::move(onOpen); }

::core::tui::Size DropdownSelectImpl::controlSize() const {
    // Several chosen options, and one a server's answer lacks, can be wider than any option.
    int const shown = std::max(widestLabel(_list.options()), displayWidth(_list.shownText()));
    return withCaption({.width = shown + 4 + marksWidth(), .height = 1});
}

std::string DropdownSelectImpl::probeText() const { return _list.shownText(); }

// The list follows the field when it moves (a scroll, a resized terminal): the field is drawn before the overlays.
void DropdownSelectImpl::paintControl(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    auto const* style = &theme.buttonDisabled;
    if (actionable()) {
        style = hasFocus() || _popup.isOpen() ? &theme.buttonFocused : &theme.buttonNormal;
    }
    auto control = paintCaption(canvas);
    control.putString(0, 0, "[" + _list.shownText() + " ▾]", *style);
    paintMarks(control);
    if (_popup.isOpen()) {
        _popup.place(anchor());
    }
}

EventResult DropdownSelectImpl::key(::core::tui::KeyEvent const& key) {
    // Alt+Down opens a drop-down where Down alone is the container's, as in an edited table cell.
    bool const down = isKey(key, KeyCode::Down) && (isPlain(key) || matchesChord("Alt+Down", key));
    if (!isActivation(key) && !down) {
        return EventResult::Ignored;
    }
    if (!canOpen()) {
        return EventResult::Ignored;
    }
    // Taken even when there is nothing to list yet: the user opened the select. Nothing of it is read after this.
    static_cast<void>(open());
    return EventResult::Handled;
}

bool DropdownSelectImpl::canOpen() const { return !_popup.isOpen() && actionable() && !readOnly() && fieldDrawn(); }

void DropdownSelectImpl::activate() { static_cast<void>(open()); }

// The list takes the focus last: the focus leaving its old place may run a handler (a field committing what was
// typed), which may destroy this select, or close the list by putting the select out of reach. `onOpen` runs last for
// the same reason, from a copy, and nothing of this select is touched after it.
bool DropdownSelectImpl::open() {
    if (!canOpen()) {
        return false;
    }
    // The server's options answer the last text searched for, and a new opening starts from none.
    bool const searchedBefore = _list.open() && _list.search() == ui::SelectSearch::Server;
    if (_list.options().empty() && !overlaySearch()) {
        // Nothing to show; the user still asked, and the handler may fetch what to show next time.
        ui::Action const onOpen = _onOpen;
        if (onOpen) {
            onOpen();
        }
        return false;
    }
    fillPopup();
    auto const handlers = [onOpen = _onOpen, onSearch = searchedBefore ? _onSearch : nullptr] {
        // Called from copies, since either may end in the select's destruction.
        if (onSearch) {
            onSearch(std::string{});
        }
        if (onOpen) {
            onOpen();
        }
    };
    bool const focused = _popup.open(anchor());
    if (focused) {
        handlers();
    }
    return focused;
}

// Optimistic, like the other choosers: the field shows the choice at once.
void DropdownSelectImpl::choose(std::size_t row) {
    if (!actionable() || readOnly()) {
        _popup.close();
        return;
    }
    if (!_list.choose(row)) {
        // A heading, or a list without an option to choose.
        return;
    }
    if (_list.multiple()) {
        fillPopup();
        refresh();
        auto const handler = _onChosen;
        if (handler) {
            handler(_list.chosen());
        }
        return;
    }
    ui::Key picked = _list.chosen().front();
    _popup.close();
    auto const handler = _onSelect;
    if (handler) {
        handler(std::move(picked));
    }
}

void DropdownSelectImpl::fillPopup() {
    std::vector<::core::tui::ListItem> rows;
    rows.reserve(std::max<std::size_t>(_list.rows().size(), 1));
    for (auto const& row : _list.rows()) {
        auto const& option = _list.options().at(row.option);
        rows.push_back(
            ::core::tui::ListItem{.label = row.heading ? option.group : option.label, .enabled = !row.heading});
    }
    if (rows.empty()) {
        // Only a list with a search line opens without an option.
        rows.push_back(
            ::core::tui::ListItem{.label = _list.searched().empty() ? "No entries" : "No matches", .enabled = false});
    }
    _popup.rows().setItems(std::move(rows));
    if (auto const row = _list.highlighted()) {
        _popup.rows().setSelectedIndex(*row);
    }
}

void DropdownSelectImpl::searchFor(std::string text) {
    if (!_list.setSearched(std::move(text))) {
        return;
    }
    fillPopup();
    _popup.place(anchor(), true);
    refresh();
    auto const handler = _list.search() == ui::SelectSearch::Server ? _onSearch : nullptr;
    if (handler) {
        handler(_list.searched());
    }
}

int DropdownSelectImpl::markWidth() const {
    if (_list.multiple()) {
        // `[1] `, as wide for every option as for the last one chosen.
        return static_cast<int>(std::to_string(_list.chosen().size()).size()) + 3;
    }
    return _list.rich() ? 2 : 0;
}

std::optional<EventResult> DropdownSelectImpl::overlayKey(::core::tui::KeyEvent const& key, std::size_t highlighted) {
    if (!_list.rich()) {
        return std::nullopt;
    }
    static constexpr std::array<std::pair<KeyCode, ui::SelectMove>, 6> kMoves = {
        {{KeyCode::Up, ui::SelectMove::Up},
         {KeyCode::Down, ui::SelectMove::Down},
         {KeyCode::PageUp, ui::SelectMove::PageUp},
         {KeyCode::PageDown, ui::SelectMove::PageDown},
         {KeyCode::Home, ui::SelectMove::First},
         {KeyCode::End, ui::SelectMove::Last}}};
    std::optional<ui::SelectMove> move;
    for (auto const& [code, step] : kMoves) {
        if (isKey(key, code)) {
            move = step;
        }
    }
    if (move && isPlain(key)) {
        _list.highlight(highlighted);
        int const shown = _popup.rows().screenBounds().height - (overlaySearch() ? 1 : 0);
        _list.move(*move, static_cast<std::size_t>(std::max(shown, 1)));
        if (auto const row = _list.highlighted()) {
            _popup.rows().setSelectedIndex(*row);
        }
        refresh();
        return EventResult::Handled;
    }
    auto const searched = overlaySearch();
    if (!searched) {
        return std::nullopt;
    }
    if (isKey(key, KeyCode::Backspace) && isPlain(key)) {
        std::string text = *searched;
        // One code point: its continuation bytes, then its first.
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0U) == 0x80U) {
            text.pop_back();
        }
        if (!text.empty()) {
            text.pop_back();
        }
        searchFor(std::move(text));
        return EventResult::Handled;
    }
    if (matchesChord("Ctrl+U", key)) {
        searchFor({});
        return EventResult::Handled;
    }
    using ::core::tui::Modifier;
    bool const chord = (key.modifiers & (Modifier::Ctrl | Modifier::Alt | Modifier::Super)) != Modifier::None;
    char32_t const typed = typedCodepoint(key);
    if (!chord && typed >= U' ' && typed != U'\x7f') {
        searchFor(*searched + utf8Of(typed));
    }
    // The search line has the keyboard: a key it has no use for does nothing.
    return EventResult::Handled;
}

std::optional<std::string> DropdownSelectImpl::overlaySearch() const {
    return _list.search() == ui::SelectSearch::None ? std::nullopt : std::optional{_list.searched()};
}

// A search is one line: what is pasted ends at its first line break.
void DropdownSelectImpl::overlayPaste(std::string_view text) {
    searchFor(_list.searched() + std::string{text.substr(0, text.find_first_of("\r\n"))});
}

bool DropdownSelectImpl::overlayWheel(bool down) {
    if (!_list.rich()) {
        return false;
    }
    _list.move(down ? ui::SelectMove::Down : ui::SelectMove::Up, 1);
    if (auto const row = _list.highlighted()) {
        _popup.rows().setSelectedIndex(*row);
    }
    refresh();
    return true;
}

// A heading and how many options it has, bold; or an option: its mark, its label, and its detail, muted, against the
// right edge while the row has room for it. What the search text matches is underlined.
bool DropdownSelectImpl::overlayPaint(std::size_t index, bool highlighted, ::core::tui::Canvas& row) const {
    if (!_list.rich() || index >= _list.rows().size()) {
        return false;
    }
    auto const& theme = row.theme();
    ui::SelectRow const& shown = _list.rows().at(index);
    ui::SelectOption const& option = _list.options().at(shown.option);
    ::core::tui::Rect const line{.x = 0, .y = 0, .width = row.width(), .height = 1};
    if (shown.heading) {
        row.fill(line, ' ', theme.listItem);
        ::core::tui::Style heading = theme.listItem;
        heading.bold = true;
        row.putString(0, 0, option.group + " (" + std::to_string(shown.count) + ")", heading);
        return true;
    }
    ::core::tui::Style const& style = highlighted ? theme.listItemSelected : theme.listItem;
    row.fill(line, ' ', style);
    int column = row.putString(0, 0, highlighted ? "▶ " : "  ", style);
    std::size_t const place = _list.placeOf(option.key);
    if (_list.multiple()) {
        std::string const number = place > 0 ? std::to_string(place) : std::string{};
        std::string const room(static_cast<std::size_t>(markWidth()) - 3 - number.size(), ' ');
        row.putString(0, column, "[" + room + number + "]", style);
    } else if (place > 0) {
        row.putString(0, column, "✓", style);
    }
    column += markWidth();
    auto const put = [&row](int from, std::string_view text, std::vector<ui::TextMatch> const& matches,
                            ::core::tui::Style const& plain) {
        ::core::tui::Style marked = plain;
        marked.underline = true;
        std::size_t done = 0;
        for (ui::TextMatch const& match : matches) {
            from += row.putString(0, from, text.substr(done, match.begin - done), plain);
            from += row.putString(0, from, text.substr(match.begin, match.size), marked);
            done = match.begin + match.size;
        }
        return from + row.putString(0, from, text.substr(done), plain);
    };
    int const end = put(column, option.label, shown.labelMatches, style);
    int const detail = displayWidth(option.detail);
    if (detail > 0 && end + 2 + detail <= row.width()) {
        ::core::tui::Style muted = theme.textMuted;
        muted.bg = style.bg;
        put(row.width() - detail, option.detail, shown.detailMatches, muted);
    }
    return true;
}

// The field draws on its first row below its caption, whatever height it was laid out at.
::core::tui::Rect DropdownSelectImpl::anchor() const {
    auto const field = view().screenBounds();
    // The bounds are what is drawn: rows scrolled off the top took the caption with them.
    int const row = std::max(0, captionRows() - drawShift().y);
    return {.x = field.x, .y = field.y + row, .width = field.width, .height = 1};
}

int DropdownSelectImpl::overlayWidth() const {
    int widest = 0;
    for (ui::SelectOption const& option : _list.options()) {
        int const detail = displayWidth(option.detail);
        widest = std::max({widest, 2 + markWidth() + displayWidth(option.label) + (detail > 0 ? 2 + detail : 0),
                           option.group.empty() ? 0 : displayWidth(option.group) + 8});
    }
    if (overlaySearch()) {
        // Room for a word, and for the line that says nothing was found.
        widest = std::max(widest, 16);
    }
    return std::max(widest, view().screenBounds().width);
}

bool DropdownSelectImpl::fieldDrawn() const { return view().screen() != nullptr && !view().screenBounds().empty(); }

namespace {

std::string menuRowLabel(ui::MenuEntry const& entry) {
    std::string label;
    if (entry.checked.has_value()) {
        label += *entry.checked ? "[x] " : "[ ] ";
    }
    label += entry.label;
    if (!entry.items.empty()) {
        label += " >";
    }
    if (!entry.keys.empty()) {
        label += "  " + entry.keys;
    }
    return label;
}

// A row's label and, two cells after it, its description.
int menuRowWidth(ui::MenuEntry const& entry) {
    int const label = displayWidth(menuRowLabel(entry));
    return entry.description.empty() ? label : label + 2 + displayWidth(entry.description);
}

// NOLINTNEXTLINE(misc-no-recursion): one level per submenu, as deep as the document nests them.
int widestMenuRow(std::vector<ui::MenuEntry> const& entries) {
    int widest = 0;
    for (auto const& entry : entries) {
        widest = std::max({widest, menuRowWidth(entry), widestMenuRow(entry.items)});
    }
    return widest;
}

// The entries of the level @p path names; empty when it names none.
std::vector<ui::MenuEntry> const& menuLevel(std::vector<ui::MenuEntry> const& entries,
                                            std::vector<std::size_t> const& path) {
    static std::vector<ui::MenuEntry> const kNone;
    std::vector<ui::MenuEntry> const* level = &entries;
    for (std::size_t const index : path) {
        if (index >= level->size()) {
            return kNone;
        }
        level = &level->at(index).items;
    }
    return *level;
}

// Whether every entry on @p path is enabled.
bool menuPathEnabled(std::vector<ui::MenuEntry> const& entries, std::vector<std::size_t> const& path) {
    std::vector<ui::MenuEntry> const* level = &entries;
    for (std::size_t const index : path) {
        if (index >= level->size() || !level->at(index).enabled) {
            return false;
        }
        level = &level->at(index).items;
    }
    return true;
}

// The rows of one level: a separator a row the cursor skips, an entry disabled when it or the level is, or a heading.
std::vector<::core::tui::ListItem> menuRows(std::vector<ui::MenuEntry> const& level, bool enabled) {
    std::vector<::core::tui::ListItem> rows;
    rows.reserve(level.size());
    for (auto const& entry : level) {
        if (entry.separator) {
            rows.push_back(::core::tui::ListItem{.filterText = std::string{kSeparatorRow}, .enabled = false});
        } else {
            rows.push_back(::core::tui::ListItem{.label = menuRowLabel(entry),
                                                 .description = entry.description,
                                                 .enabled = enabled && entry.enabled && !entry.heading});
        }
    }
    return rows;
}

// The path to choose for the entry at @p index of the level @p path shows: none for a separator, a heading, an entry
// with a submenu, or an entry that is disabled or inside a disabled one.
std::optional<std::vector<std::size_t>> menuChoice(std::vector<ui::MenuEntry> const& entries,
                                                   std::vector<std::size_t> const& path, std::size_t index) {
    auto const& level = menuLevel(entries, path);
    if (index >= level.size() || level.at(index).separator || level.at(index).heading ||
        !level.at(index).items.empty() || !level.at(index).enabled || !menuPathEnabled(entries, path)) {
        return std::nullopt;
    }
    auto chosen = path;
    chosen.push_back(index);
    return chosen;
}

}  // namespace

// The level shown is kept while it still exists in the new tree, so a binding that relabels an entry does not throw
// the user out of the submenu they are in.
namespace {

// Gives @p list the level of @p entries at @p path, the highlight on @p highlighted or the entry nearest to it, after
// it first, that the cursor can rest on.
void fillMenuLevel(::core::tui::List& list, std::vector<ui::MenuEntry> const& entries,
                   std::vector<std::size_t> const& path, std::size_t highlighted) {
    auto rows = menuRows(menuLevel(entries, path), menuPathEnabled(entries, path));
    auto const count = rows.size();
    list.setItems(std::move(rows));
    if (count == 0) {
        return;
    }
    list.setSelectedIndex(std::min(highlighted, count - 1));
    auto const rests = [&list] { return list.items().at(list.selectedIndex()).enabled; };
    if (!rests()) {
        list.selectNext();
    }
    if (!rests()) {
        list.selectPrevious();
    }
}

// Where the entry at @p index of @p before is in @p after: found by its place in the list both were made from, or at
// the same index when the lists name no places. None when it is gone.
std::optional<std::size_t> followEntry(std::vector<ui::MenuEntry> const& before, std::size_t index,
                                       std::vector<ui::MenuEntry> const& after) {
    if (index < before.size() && before.at(index).place) {
        auto const found = std::ranges::find(after, before.at(index).place, &ui::MenuEntry::place);
        return found == after.end() ? std::nullopt
                                    : std::optional{static_cast<std::size_t>(std::distance(after.begin(), found))};
    }
    return index < after.size() ? std::optional{index} : std::nullopt;
}

// Carries @p path and the highlight on row @p highlighted of its level from @p before over to @p after. The path is
// cut where its entry is gone or opens nothing any more, and the highlight is then where the path was cut.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the entries as they were, then as they are
std::size_t followMenu(std::vector<ui::MenuEntry> const& before, std::vector<ui::MenuEntry> const& after,
                       std::vector<std::size_t>& path, std::size_t highlighted) {
    std::vector<ui::MenuEntry> const* from = &before;
    std::vector<ui::MenuEntry> const* into = &after;
    for (std::size_t depth = 0; depth < path.size(); ++depth) {
        std::size_t const step = path.at(depth);
        auto const now = followEntry(*from, step, *into);
        if (!now || step >= from->size() || into->at(*now).items.empty()) {
            path.resize(depth);
            return now.value_or(step);
        }
        path.at(depth) = *now;
        from = &from->at(step).items;
        into = &into->at(*now).items;
    }
    return followEntry(*from, highlighted, *into).value_or(highlighted);
}

}  // namespace

void MenuImpl::setItems(std::vector<ui::MenuEntry> const& entries) {
    std::size_t const highlighted = followMenu(_entries, entries, _path, _list->selectedIndex());
    _entries = entries;
    showLevel(highlighted);
}

void MenuImpl::setTrigger(ui::MenuTrigger const& trigger) { static_cast<void>(trigger); }

void MenuImpl::setOnActivate(std::function<void(std::vector<std::size_t>)> onActivate) {
    _onActivate = std::move(onActivate);
}

std::vector<ui::MenuEntry> const& MenuImpl::shown() const { return menuLevel(_entries, _path); }

bool MenuImpl::levelEnabled() const { return menuPathEnabled(_entries, _path); }

void MenuImpl::showLevel(std::size_t highlighted) {
    fillMenuLevel(*_list, _entries, _path, highlighted);
    _top = 0;
    refresh();
}

void MenuImpl::highlight(std::size_t index) {
    if (index < shown().size()) {
        _list->setSelectedIndex(index);
        refresh();
    }
}

void MenuImpl::enter(std::size_t index) {
    _path.push_back(index);
    showLevel(0);
}

void MenuImpl::leave() {
    if (_path.empty()) {
        return;
    }
    auto const from = _path.back();
    _path.pop_back();
    showLevel(from);
}

::core::tui::Size MenuImpl::measureNatural() const {
    std::size_t tallest = _entries.size();
    for (auto const& entry : _entries) {
        tallest = std::max(tallest, entry.items.size());
    }
    return {.width = widestMenuRow(_entries) + 2, .height = std::max(1, static_cast<int>(tallest))};
}

std::string MenuImpl::probeText() const {
    auto const index = _list->selectedIndex();
    return index < shown().size() ? shown().at(index).label : std::string{};
}

void MenuImpl::paint(::core::tui::Canvas& canvas) {
    _top = scrolledTop(*_list, {.top = _top, .rows = canvas.height()});
    paintRows(*_list, _top, {.reachable = actionable(), .focused = hasFocus()}, canvas);
}

// The handler gets the path, and may destroy this menu.
void MenuImpl::activate() {
    auto const index = _list->selectedIndex();
    if (index >= shown().size() || !actionable()) {
        return;
    }
    auto const& entry = shown().at(index);
    if (!entry.items.empty()) {
        enter(index);
        return;
    }
    auto choice = menuChoice(_entries, _path, index);
    if (!choice) {
        return;
    }
    auto path = std::move(*choice);
    // Choosing closes the submenus, as a menu does: the next choice starts from the top, at the entry it went
    // down from.
    if (!_path.empty()) {
        auto const from = _path.front();
        _path.clear();
        showLevel(from);
    }
    auto const handler = _onActivate;
    if (handler) {
        handler(std::move(path));
    }
}

void MenuImpl::click(::core::tui::Point cell) {
    if (cell.y < 0) {
        return;
    }
    auto const index = _top + static_cast<std::size_t>(cell.y);
    if (index < shown().size() && !shown().at(index).separator) {
        _list->setSelectedIndex(index);
        activate();
    }
}

std::optional<EventResult> MenuImpl::listKey(::core::tui::KeyEvent const& key) {
    if (isActivation(key)) {
        activate();
        return EventResult::Handled;
    }
    if (!isPlain(key)) {
        return std::nullopt;
    }
    if (isKey(key, KeyCode::Right)) {
        auto const index = _list->selectedIndex();
        if (index < shown().size() && !shown().at(index).items.empty()) {
            enter(index);
            return EventResult::Handled;
        }
        return std::nullopt;
    }
    if ((isKey(key, KeyCode::Left) || isKey(key, KeyCode::Backspace)) && !_path.empty()) {
        leave();
        return EventResult::Handled;
    }
    return std::nullopt;
}

namespace {

// What a plain key does to a menu list's level: Right on an entry with a submenu opens it, Left or Backspace below the
// top level goes up one.
enum class LevelMove : std::uint8_t { None, Enter, Leave };

LevelMove levelMove(::core::tui::KeyEvent const& key, std::vector<ui::MenuEntry> const& entries,
                    std::vector<std::size_t> const& path, std::size_t highlighted) {
    if (!isPlain(key)) {
        return LevelMove::None;
    }
    auto const& level = menuLevel(entries, path);
    if (isKey(key, KeyCode::Right) && highlighted < level.size() && !level.at(highlighted).items.empty()) {
        return LevelMove::Enter;
    }
    if ((isKey(key, KeyCode::Left) || isKey(key, KeyCode::Backspace)) && !path.empty()) {
        return LevelMove::Leave;
    }
    return LevelMove::None;
}

}  // namespace

// The level shown is kept while it still exists in the new tree, so a binding that relabels an entry does not throw
// the user out of the submenu they are in.
void MenuButtonImpl::setItems(std::vector<ui::MenuEntry> const& entries) {
    std::size_t const highlighted = followMenu(_entries, entries, _path, _popup.rows().selectedIndex());
    _entries = entries;
    if (_popup.isOpen() && _entries.empty()) {
        _popup.close();
    } else if (_popup.isOpen()) {
        fillPopup(highlighted);
    }
    refresh();
}

void MenuButtonImpl::setTrigger(ui::MenuTrigger const& trigger) { assign(_trigger, trigger); }

void MenuButtonImpl::setOnActivate(std::function<void(std::vector<std::size_t>)> onActivate) {
    _onActivate = std::move(onActivate);
}

// The label and a `▾`, or a `↕` for a menu that chooses one of several values; an icon-only trigger its icon's glyph,
// else its accessible name, so it is never blank. An avatar's initials stand in brackets before the label: the
// terminal has no circle to put them in.
std::string MenuButtonImpl::triggerText() const {
    if (!_trigger.label.empty()) {
        // The second line of a two-line trigger follows the label on the terminal's one row.
        std::string const avatar = _trigger.avatar.empty() ? std::string{} : "[" + _trigger.avatar + "] ";
        return avatar + _trigger.label + (_trigger.detail.empty() ? std::string{} : " · " + _trigger.detail) +
               (_trigger.caret == ui::MenuCaret::UpDown ? " ↕" : " ▾");
    }
    std::string_view const glyph = ui::iconGlyph(_trigger.icon);
    if (!glyph.empty()) {
        return std::string{glyph};
    }
    return accessibleName().empty() ? std::string{"▾"} : accessibleName();
}

::core::tui::Size MenuButtonImpl::measureNatural() const {
    return {.width = displayWidth(triggerText()) + 2, .height = 1};
}

// The list follows the trigger when it moves: the trigger is drawn before the overlays.
void MenuButtonImpl::paint(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    ::core::tui::Style style = theme.buttonDisabled;
    if (actionable()) {
        style = hasFocus() || _popup.isOpen() ? theme.buttonFocused : theme.buttonNormal;
        // As a push button: primary is bold, danger bold in the error colour, ghost plain.
        if (_trigger.emphasis == ui::ButtonEmphasis::Primary || _trigger.emphasis == ui::ButtonEmphasis::Danger) {
            style.bold = true;
        }
        if (_trigger.emphasis == ui::ButtonEmphasis::Danger) {
            style.fg = theme.error.fg;
        }
    }
    canvas.putString(0, 0, "[" + triggerText() + "]", style);
    if (_popup.isOpen()) {
        _popup.place(anchor());
    }
}

EventResult MenuButtonImpl::key(::core::tui::KeyEvent const& key) {
    if (isActivation(key) || (isPlain(key) && isKey(key, KeyCode::Down))) {
        return open() ? EventResult::Handled : EventResult::Ignored;
    }
    return EventResult::Ignored;
}

void MenuButtonImpl::activate() { static_cast<void>(open()); }

bool MenuButtonImpl::open() {
    if (_popup.isOpen() || !actionable() || !triggerDrawn() || _entries.empty()) {
        return false;
    }
    _path.clear();
    fillPopup(0);
    return _popup.open(anchor());
}

void MenuButtonImpl::pick(std::size_t index) {
    auto const& level = menuLevel(_entries, _path);
    if (index >= level.size() || !actionable()) {
        return;
    }
    if (!level.at(index).items.empty()) {
        if (level.at(index).enabled) {
            enter(index);
        }
        return;
    }
    auto choice = menuChoice(_entries, _path, index);
    if (!choice) {
        return;
    }
    _popup.close();
    auto const handler = _onActivate;
    if (handler) {
        handler(std::move(*choice));
    }
}

void MenuButtonImpl::enter(std::size_t index) {
    _path.push_back(index);
    fillPopup(0);
    _popup.place(anchor(), true);
}

void MenuButtonImpl::leave() {
    if (_path.empty()) {
        return;
    }
    auto const from = _path.back();
    _path.pop_back();
    fillPopup(from);
    _popup.place(anchor(), true);
}

void MenuButtonImpl::fillPopup(std::size_t highlighted) {
    fillMenuLevel(_popup.rows(), _entries, _path, highlighted);
    refresh();
}

::core::tui::Rect MenuButtonImpl::anchor() const {
    auto const trigger = view().screenBounds();
    return {.x = trigger.x, .y = trigger.y, .width = trigger.width, .height = 1};
}

bool MenuButtonImpl::triggerDrawn() const { return view().screen() != nullptr && !view().screenBounds().empty(); }

std::optional<EventResult> MenuButtonImpl::overlayKey(::core::tui::KeyEvent const& key, std::size_t highlighted) {
    switch (levelMove(key, _entries, _path, highlighted)) {
        case LevelMove::Enter:
            enter(highlighted);
            return EventResult::Handled;
        case LevelMove::Leave:
            leave();
            return EventResult::Handled;
        case LevelMove::None:
        default:
            return std::nullopt;
    }
}

int MenuButtonImpl::overlayWidth() const { return std::max(widestMenuRow(_entries) + 2, view().screenBounds().width); }

// The list takes the focus last: the focus leaving its old place may run a handler, which may destroy the owner.
bool MenuPopup::open(std::vector<ui::MenuEntry> entries, ::core::tui::Rect anchor,
                     std::function<void(std::vector<std::size_t>)> onChoose) {
    if (_list.isOpen() || !_owner->actionable() || entries.empty()) {
        return false;
    }
    _entries = std::move(entries);
    _onChoose = std::move(onChoose);
    _anchor = anchor;
    _path.clear();
    fill(0);
    return _list.open(_anchor);
}

void MenuPopup::place(::core::tui::Rect anchor) {
    _anchor = anchor;
    _list.place(_anchor, false);
}

void MenuPopup::pick(std::size_t index) {
    auto const& level = menuLevel(_entries, _path);
    if (index >= level.size() || !_owner->actionable()) {
        return;
    }
    if (!level.at(index).items.empty()) {
        if (level.at(index).enabled) {
            enter(index);
        }
        return;
    }
    auto choice = menuChoice(_entries, _path, index);
    if (!choice) {
        return;
    }
    // A copy: the handler may destroy the owner, and this popup with it.
    auto const handler = _onChoose;
    _list.close();
    if (handler) {
        handler(std::move(*choice));
    }
}

void MenuPopup::enter(std::size_t index) {
    _path.push_back(index);
    fill(0);
    _list.place(_anchor, true);
}

void MenuPopup::leave() {
    if (_path.empty()) {
        return;
    }
    auto const from = _path.back();
    _path.pop_back();
    fill(from);
    _list.place(_anchor, true);
}

void MenuPopup::fill(std::size_t highlighted) {
    fillMenuLevel(_list.rows(), _entries, _path, highlighted);
    _owner->refresh();
}

std::optional<EventResult> MenuPopup::overlayKey(::core::tui::KeyEvent const& key, std::size_t highlighted) {
    switch (levelMove(key, _entries, _path, highlighted)) {
        case LevelMove::Enter:
            enter(highlighted);
            return EventResult::Handled;
        case LevelMove::Leave:
            leave();
            return EventResult::Handled;
        case LevelMove::None:
        default:
            return std::nullopt;
    }
}

int MenuPopup::overlayWidth() const { return widestMenuRow(_entries) + 2; }

void TabsImpl::setTabs(std::vector<std::string> const& tabs) { assign(_labels, tabs); }

// The highlight only: which page shows is the mount's, through each page slot's own visible flag. A child's
// position says nothing about its tab, because the pages arrive in the order their tabs were first shown.
void TabsImpl::setSelected(std::size_t index) { assign(_selected, index); }

void TabsImpl::setOnSelect(std::function<void(std::size_t)> onSelect) { _onSelect = std::move(onSelect); }

void TabsImpl::setBarShown(bool shown) {
    if (shown != _barShown) {
        _barShown = shown;
        refresh();
    }
}

void TabsImpl::setInset(int inset) {
    _insetRows = layout::stepCells(inset, ui::Axis::Vertical);
    _insetColumns = layout::stepCells(inset, ui::Axis::Horizontal);
    if (!_pageInsetGiven) {
        _pageRows = _insetRows;
        _pageColumns = _insetColumns;
    }
    refresh();
}

void TabsImpl::setPageInset(int inset) {
    _pageInsetGiven = true;
    _pageRows = layout::stepCells(inset, ui::Axis::Vertical);
    _pageColumns = layout::stepCells(inset, ui::Axis::Horizontal);
    refresh();
}

std::string TabsImpl::labelText(std::size_t index) const {
    auto const& label = _labels.at(index);
    return index == _selected ? "[" + label + "]" : " " + label + " ";
}

::core::tui::Size TabsImpl::measureNatural() const {
    int bar = 0;
    for (std::size_t index = 0; index < _labels.size(); ++index) {
        bar += displayWidth(labelText(index));
    }
    auto body = stackNaturalSize(children(), ui::Axis::Vertical, 0);
    body.width += 2 * _pageColumns;
    body.height += 2 * _pageRows;
    if (!_barShown) {
        return body;
    }
    return {.width = std::max(bar + _insetColumns, body.width), .height = 1 + body.height};
}

std::string TabsImpl::probeText() const { return _selected < _labels.size() ? _labels.at(_selected) : std::string{}; }

// A shown bar keeps its one row, with no blank row under it: a terminal row costs more than the separation earns.
std::vector<::core::tui::Rect> TabsImpl::childAreas(::core::tui::Size size) const {
    int const barRows = _barShown ? 1 : 0;
    // Each page fills the area under the bar and pads its own content.
    return stackAreas(children(),
                      {.x = 0, .y = barRows, .width = size.width, .height = std::max(0, size.height - barRows)},
                      StackSpec{.axis = ui::Axis::Vertical});
}

// The width of the labels from @p first to @p last, both included.
int TabsImpl::labelsWidth(std::size_t first, std::size_t last) const {
    int width = 0;
    for (std::size_t index = first; index <= last && index < _labels.size(); ++index) {
        width += displayWidth(labelText(index));
    }
    return width;
}

// Moves the first drawn label so the highlighted one fits in @p width columns with its markers: `‹` while a label is
// cut before the first, `›` while one is cut after the highlighted.
void TabsImpl::scrollToSelected(int width) {
    if (_labels.empty() || labelsWidth(0, _labels.size() - 1) <= width) {
        _first = 0;
        return;
    }
    std::size_t const target = std::min(_selected, _labels.size() - 1);
    _first = std::min(_first, target);
    int const after = target + 1 < _labels.size() ? 1 : 0;
    while (_first < target && (_first > 0 ? 1 : 0) + labelsWidth(_first, target) + after > width) {
        ++_first;
    }
}

void TabsImpl::paint(::core::tui::Canvas& canvas) {
    auto const& theme = canvas.theme();
    auto const* marked = &theme.textMuted;
    if (actionable()) {
        marked = hasFocus() ? &theme.buttonFocused : &theme.textBold;
    }
    _spans.clear();
    if (_barShown) {
        int const width = canvas.size().width;
        scrollToSelected(width - _insetColumns);
        int column = _insetColumns;
        if (_first > 0) {
            column += canvas.putString(0, column, "\u2039", theme.textMuted);
            _spans.push_back(Span{.start = _insetColumns, .end = column, .index = 0, .step = -1});
        }
        for (std::size_t index = _first; index < _labels.size(); ++index) {
            std::string const text = labelText(index);
            int const reserve = index + 1 < _labels.size() ? 1 : 0;
            if (column + displayWidth(text) + reserve > width && index != _first) {
                int const marker = std::max(column, width - 1);
                canvas.putString(0, marker, "\u203a", theme.textMuted);
                _spans.push_back(Span{.start = marker, .end = marker + 1, .index = 0, .step = 1});
                break;
            }
            int const start = column;
            column += canvas.putString(0, column, text, index == _selected ? *marked : theme.textMuted);
            _spans.push_back(Span{.start = start, .end = column, .index = index, .step = 0});
        }
    }
    placeChildren(childAreas(canvas.size()));
}

// A key a focused page widget ignored bubbles up to this view; only the tabs' own focus switches tabs.
EventResult TabsImpl::key(::core::tui::KeyEvent const& key) {
    if (!hasFocus() || !isPlain(key) || _labels.empty()) {
        return EventResult::Ignored;
    }
    bool const none = _selected >= _labels.size();
    if (isKey(key, KeyCode::Left)) {
        if (none) {
            select(_labels.size() - 1);
        } else if (_selected > 0) {
            select(_selected - 1);
        }
        return EventResult::Handled;
    }
    if (isKey(key, KeyCode::Right)) {
        if (none) {
            select(0);
        } else if (_selected + 1 < _labels.size()) {
            select(_selected + 1);
        }
        return EventResult::Handled;
    }
    return EventResult::Ignored;
}

// A press anywhere on the tabs that no page widget takes bubbles here, so only a tab's label focuses and selects.
// Taking the focus may run a handler (a field committing) that destroys the tabs.
void TabsImpl::click(::core::tui::Point cell) {
    if (!_barShown || cell.y != 0 || !focusable()) {
        return;
    }
    // Through what the last paint drew: a marker moves the highlight one tab, as Left and Right do.
    for (Span const& span : _spans) {
        if (cell.x < span.start || cell.x >= span.end) {
            continue;
        }
        if (!focusWidget(context(), this)) {
            return;
        }
        if (span.step < 0 && _selected > 0 && _selected < _labels.size()) {
            select(_selected - 1);
        } else if (span.step > 0 && _selected + 1 < _labels.size()) {
            select(_selected + 1);
        } else if (span.step == 0) {
            select(span.index);
        }
        return;
    }
}

// Optimistic, like the other choosers: the bar shows the choice at once, and the mount swaps the pages. The mount may
// set the highlight back from inside the handler, when the new page fails to mount; nothing here touches the tabs
// after the handler. It is reached only from `key`, which `dispatch` calls only while the tabs are actionable, and
// from `click`, after the release has checked that and `focusWidget` has refused tabs that are not.
void TabsImpl::select(std::size_t index) {
    if (index >= _labels.size() || index == _selected) {
        return;
    }
    _selected = index;
    refresh();
    auto const handler = _onSelect;
    if (handler) {
        handler(index);
    }
}

}  // namespace morph::tui::detail
