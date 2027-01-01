// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <core/tui/Canvas.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/List.hpp>
#include <core/tui/Rect.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/select_list.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui/widget.hpp"

namespace morph::tui::detail {

/// What a list's view asks the widget that owns it.
class ListOwner {
public:
    ListOwner() = default;
    virtual ~ListOwner() = default;
    ListOwner(ListOwner const&) = delete;
    ListOwner& operator=(ListOwner const&) = delete;
    ListOwner(ListOwner&&) = delete;
    ListOwner& operator=(ListOwner&&) = delete;

    /// A key the owner handles before the list does; nullopt lets the list have it. It may end in a handler that
    /// destroys the widget: the view touches nothing after it.
    [[nodiscard]] virtual std::optional<::core::tui::EventResult> listKey(::core::tui::KeyEvent const& key) = 0;
};

/// The view of a list widget: a core::tui::List that keeps the highlighted row and moves it on Up, Down, Home, End,
/// PageUp and PageDown, whose rows @p owner paints, and whose input reaches it only while @p owner is actionable. A
/// key goes to @p lists first. Tab and Esc are left to the frontend and to dialogs: List would report Esc as a
/// cancel. Its class lives in list_widgets.cpp, for the reason `makeView` gives.
[[nodiscard]] std::unique_ptr<::core::tui::List> makeListView(WidgetBase& owner, ListOwner& lists);

/// What an `OverlayList` asks of the widget it serves.
class OverlayListClient {
public:
    OverlayListClient() = default;
    virtual ~OverlayListClient() = default;
    OverlayListClient(OverlayListClient const&) = delete;
    OverlayListClient& operator=(OverlayListClient const&) = delete;
    OverlayListClient(OverlayListClient&&) = delete;
    OverlayListClient& operator=(OverlayListClient&&) = delete;

    /// Chooses, or opens the submenu of, the row at @p index: activation or a click on it. It may end in a handler
    /// that destroys the client and its list: the list touches nothing after it.
    virtual void overlayPick(std::size_t index) = 0;
    /// A key the list leaves after activation, Esc and Tab, with the row it highlights; nullopt lets the list have it.
    [[nodiscard]] virtual std::optional<::core::tui::EventResult> overlayKey(::core::tui::KeyEvent const& key,
                                                                             std::size_t highlighted) = 0;
    /// The list's width, in cells.
    [[nodiscard]] virtual int overlayWidth() const = 0;
    /// Whether what the list hangs from is on the screen, so the list can be used.
    [[nodiscard]] virtual bool overlayAnchored() const = 0;
    /// The open list is closing; it runs no handler.
    virtual void overlayClosed() = 0;
    /// What the list is searched for, which it draws on a line of its own above the rows; nullopt for a list without
    /// a search line. While there is one, Space is a character of the text and only Enter picks.
    [[nodiscard]] virtual std::optional<std::string> overlaySearch() const { return std::nullopt; }
    /// Text pasted into the open list. It may end in a handler that destroys the client.
    virtual void overlayPaste(std::string_view text) { static_cast<void>(text); }
    /// The wheel moved by one row; false lets the list move its highlight itself.
    [[nodiscard]] virtual bool overlayWheel(bool down) {
        static_cast<void>(down);
        return false;
    }
    /// Draws the row at @p index in @p row, a canvas one line high; false lets the list draw its item.
    [[nodiscard]] virtual bool overlayPaint(std::size_t index, bool highlighted, ::core::tui::Canvas& row) const {
        static_cast<void>(index);
        static_cast<void>(highlighted);
        static_cast<void>(row);
        return false;
    }
};

/// The rows of a dropdown or a menu shown as an overlay list for @p owner: below an anchor (above it when there is
/// more room there), moved left as far as it takes to fit the screen. While open it holds the focus, the owner is in
/// `Context::popups`, and Enter, Space or the release of a left press on a row picks it, the wheel moves the
/// highlight, Esc closes it, and Tab closes it and leaves the key to the frontend. Losing the focus closes it. While
/// it cannot be used (the owner out of reach, its anchor off the screen, no room for a row) it is not drawn and takes
/// no input, and the next input that reaches it closes it: closing while the screen draws would change the overlay
/// list it draws from. Destroying it closes it without moving the focus back.
class OverlayList {
public:
    OverlayList(WidgetBase& owner, OverlayListClient& client);
    ~OverlayList();
    OverlayList(OverlayList const&) = delete;
    OverlayList& operator=(OverlayList const&) = delete;
    OverlayList(OverlayList&&) = delete;
    OverlayList& operator=(OverlayList&&) = delete;

    /// The list, open or not, to fill with rows before `open` and while open.
    [[nodiscard]] ::core::tui::List& rows() noexcept { return *_list; }
    /// The open list, or null.
    [[nodiscard]] ::core::tui::Component const* openList() const noexcept { return _open ? _list.get() : nullptr; }
    [[nodiscard]] bool isOpen() const noexcept { return _open; }
    /// Shows the rows it holds below @p anchor, in screen cells, from the first, and gives the list the focus. Whether
    /// it is open and focused afterwards; it does not open where there is no room for a row. The focus leaving its old
    /// place may run a handler that destroys the owner, so the caller touches nothing of it after a false return.
    bool open(::core::tui::Rect anchor);
    /// Hides the list and gives the focus back to the owner when the list had it.
    void close();
    /// Moves the open list to hang from @p anchor and shows it when it is not shown: after its anchor moved, or its
    /// rows changed in number. From the first row when @p fromTop.
    void place(::core::tui::Rect anchor, bool fromTop = false);
    /// Whether the press that has just ended closed the list by taking the focus from it, asked once: the click on the
    /// owner's button that this press makes leaves it closed.
    [[nodiscard]] bool takeClosedByPress() noexcept { return std::exchange(_closedByPress, false); }
    /// Whether the list can be used: the owner is actionable, the client anchored, and there is room for a row.
    [[nodiscard]] bool usable() const;

private:
    class View;
    /// Where the list goes: its top left corner, in screen cells, and how many rows it may take there.
    struct Placement {
        ::core::tui::Point origin{};  ///< The top left corner.
        int rows = 0;                 ///< The rows it may take; none when there is no room.
    };
    [[nodiscard]] Placement placement(::core::tui::Rect anchor) const;
    /// The lines above the rows: 1 while the list has a search line.
    [[nodiscard]] int headRows() const { return _client->overlaySearch() ? 1 : 0; }

    WidgetBase* _owner;
    OverlayListClient* _client;
    std::unique_ptr<::core::tui::List> _list;  ///< A View, shown as an overlay while open.
    ::core::tui::Point _at{};                  ///< Where the open list is shown, in screen cells.
    int _rows = 0;                             ///< How many lines the open list may take where it is shown.
    std::size_t _top = 0;                      ///< The first row the open list shows, as of the last frame.
    bool _open = false;
    bool _closedByPress = false;
};

/// Select, radio style: every option on its own row, `(•)` marking the selected one; Space, Enter or a click on a
/// row selects. A list with fewer rows than options scrolls to keep the highlighted one in view.
///
/// It keeps the key last requested or chosen and marks the option with that key whenever the options have one, so a
/// key and the options may arrive in either order.
class RadioSelectImpl final : public TuiField<ui::SelectWidget>, private ListOwner {
public:
    explicit RadioSelectImpl(Context& context) : TuiField{context}, _list{&adopt(makeListView(*this, *this))} {}
    void setOptions(std::vector<ui::SelectOption> const& options) override;
    void setSelected(std::optional<ui::Key> const& selected) override;
    void setOnSelect(std::function<void(ui::Key)> onSelect) override;
    void setCaption(std::string_view label, bool shown) override { showCaption(label, shown); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    /// The label of the marked option; empty when none is marked. The highlighted option's row,
    /// below the caption.
    [[nodiscard]] std::optional<int> focusRow() const override {
        return captionRows() + static_cast<int>(_list->selectedIndex()) - static_cast<int>(_top);
    }
    [[nodiscard]] std::string probeText() const override;
    void activate() override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    [[nodiscard]] std::optional<::core::tui::EventResult> listKey(::core::tui::KeyEvent const& key) override;
    void rebuild();
    void choose(std::size_t index);

    ::core::tui::List* _list;
    std::size_t _top = 0;  ///< The first option shown, as of the last frame.
    std::vector<ui::SelectOption> _options;
    std::optional<ui::Key> _selected;
    std::function<void(ui::Key)> _onSelect;
};

/// Select, segmented: one row of the options, each padded by a space and joined by `│`, the marked one in the list's
/// selected-item style. Left and Right choose the previous or the next option and stop at the ends; a click on a
/// segment chooses it. It is one focus stop; Space and Enter go on outwards, so Enter reaches a dialog's default.
class SegmentedSelectImpl final : public TuiField<ui::SelectWidget> {
public:
    explicit SegmentedSelectImpl(Context& context) : TuiField{context} { adopt(makeView(*this)); }
    void setOptions(std::vector<ui::SelectOption> const& options) override;
    void setSelected(std::optional<ui::Key> const& selected) override;
    void setOnSelect(std::function<void(ui::Key)> onSelect) override { _onSelect = std::move(onSelect); }
    void setCaption(std::string_view label, bool shown) override { showCaption(label, shown); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    /// The label of the marked option; empty when none is marked.
    [[nodiscard]] std::string probeText() const override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    /// Marks option @p index and reports it, as a user's choice.
    void choose(std::size_t index);

    std::vector<ui::SelectOption> _options;
    std::optional<ui::Key> _selected;
    std::function<void(ui::Key)> _onSelect;
};

/// Select, dropdown style: one row `[label ▾]`; Enter, Space, Down or a click opens the options as a list overlay
/// below it (above it, when there is more room there), which takes the focus. It opens only from a field drawn in the
/// last frame and only where there is room for a row.
///
/// In the list Enter, Space or a click on an option chooses it, the wheel moves the highlight, Esc closes it, and Tab
/// closes it and leaves the key to the frontend; the focus then goes back to the field. The list closes as well when
/// the focus leaves it, and when the user can no longer reach the select (see `closeUnreachablePopups`); it then takes
/// no input. While its field is not drawn (scrolled out of view, squeezed, taken off the screen) the list is not shown
/// and takes no input, and the next input that reaches it closes it. Like the radio style it keeps the key requested
/// apart from the option it marks.
class DropdownSelectImpl final : public TuiField<ui::SelectWidget>, private OverlayListClient {
public:
    explicit DropdownSelectImpl(Context& context) : TuiField{context}, _popup{*this, *this} { adopt(makeView(*this)); }

    /// Replaces the options; an open list shows the new ones, and closes when there are none.
    void setOptions(std::vector<ui::SelectOption> const& options) override;
    /// Requests the option with @p selected; an open list highlights it when it is among the options.
    void setSelected(std::optional<ui::Key> const& selected) override;
    void setOnSelect(std::function<void(ui::Key)> onSelect) override;
    /// Calls @p onOpen when the user opens the list, also when there are no options and so no list to show.
    void setOnOpen(ui::Action onOpen) override;
    void setCaption(std::string_view label, bool shown) override { showCaption(label, shown); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    void setSearch(ui::SelectSearch search) override;
    void setOnSearch(std::function<void(std::string)> onSearch) override;
    void setChosenLabels(std::vector<std::string> const& labels) override;
    void setMultiple(bool multiple) override;
    void setChosen(std::vector<ui::Key> const& keys) override;
    void setOnChosen(std::function<void(std::vector<ui::Key>)> onChosen) override;
    /// What the field shows: the labels of the chosen options; empty when none is chosen.
    [[nodiscard]] std::string probeText() const override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    /// The click of a press that closed the open list does not open it again.
    [[nodiscard]] bool pressEnded() override { return _popup.takeClosedByPress(); }
    void closePopup() override { _popup.close(); }
    [[nodiscard]] ::core::tui::Component const* openPopup() const override { return _popup.openList(); }
    /// What the select lists and has chosen.
    [[nodiscard]] ui::SelectList const& list() const noexcept { return _list; }
    /// Whether the option list is open.
    [[nodiscard]] bool isOpen() const noexcept { return _popup.isOpen(); }

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    /// Opens the list; whether it is open and has the focus afterwards. When it is not, this select may be gone.
    bool open();
    /// Chooses the option of the list's row at @p row. With several to choose, the list stays open. It ends in a
    /// handler that may destroy this select.
    void choose(std::size_t row);
    /// Whether the user can open the list where it stands.
    [[nodiscard]] bool canOpen() const;
    /// Gives the open or opening list the rows and the highlight of `_list`.
    void fillPopup();
    /// Searches for @p text and, for a server's search, reports it: that ends in a handler that may destroy this
    /// select.
    void searchFor(std::string text);
    /// How many cells stand before every option's label for its mark: none in a plain list.
    [[nodiscard]] int markWidth() const;
    /// The field's first row below its caption, which the list hangs from.
    [[nodiscard]] ::core::tui::Rect anchor() const;
    /// Whether the field was drawn in the last frame, on the screen.
    [[nodiscard]] bool fieldDrawn() const;

    void overlayPick(std::size_t index) override { choose(index); }
    /// As wide as the field, or as the widest option and the marker before it.
    [[nodiscard]] int overlayWidth() const override;
    [[nodiscard]] bool overlayAnchored() const override { return fieldDrawn(); }
    /// A plain list keeps every key. One with headings moves past them, and one with a search line types into it.
    [[nodiscard]] std::optional<::core::tui::EventResult> overlayKey(::core::tui::KeyEvent const& key,
                                                                     std::size_t highlighted) override;
    /// A select keeps nothing per open list: the next opening starts a new search.
    void overlayClosed() override {}
    [[nodiscard]] std::optional<std::string> overlaySearch() const override;
    void overlayPaste(std::string_view text) override;
    [[nodiscard]] bool overlayWheel(bool down) override;
    [[nodiscard]] bool overlayPaint(std::size_t index, bool highlighted, ::core::tui::Canvas& row) const override;

    ui::SelectList _list;
    std::function<void(ui::Key)> _onSelect;
    std::function<void(std::vector<ui::Key>)> _onChosen;
    std::function<void(std::string)> _onSearch;
    ui::Action _onOpen;
    /// Last, so the list closes while the rest of the select still stands.
    OverlayList _popup;
};

/// Menu: the entries of one level as a list, which drills down into submenus. Enter, Space, Right or a click on an
/// entry with a submenu opens it; Left or Backspace goes back to the level above. Enter, Space or a click on an
/// entry without one chooses it, when it and every entry above it are enabled, and shows the top level again. A
/// checkable entry shows its mark, an entry with a submenu a `>`, and an entry's chord shows after its label, then its
/// description, muted. A separator is a `─` row the cursor skips and a click on it does nothing. A list with fewer
/// rows than entries scrolls to keep the highlighted one in view.
class MenuImpl final : public TuiWidget<ui::MenuWidget>, private ListOwner {
public:
    explicit MenuImpl(Context& context) : TuiWidget{context}, _list{&adopt(makeListView(*this, *this))} {}
    void setItems(std::vector<ui::MenuEntry> const& entries) override;
    /// A bar-style menu has no trigger; the mount never calls it.
    void setTrigger(ui::MenuTrigger const& trigger) override;
    void setOnActivate(std::function<void(std::vector<std::size_t>)> onActivate) override;
    [[nodiscard]] bool wantsFocus() const override { return true; }
    /// The label of the highlighted entry. The highlighted entry's row.
    [[nodiscard]] std::optional<int> focusRow() const override {
        return static_cast<int>(_list->selectedIndex()) - static_cast<int>(_top);
    }
    [[nodiscard]] std::string probeText() const override;
    void paint(::core::tui::Canvas& canvas) override;
    void activate() override;
    void click(::core::tui::Point cell) override;
    /// The path of the level shown, an index per level from the top; empty at the top.
    [[nodiscard]] std::vector<std::size_t> const& level() const noexcept { return _path; }
    /// Highlights the entry at @p index of the level shown, when there is one.
    void highlight(std::size_t index);

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    [[nodiscard]] std::optional<::core::tui::EventResult> listKey(::core::tui::KeyEvent const& key) override;
    /// The entries of the level shown.
    [[nodiscard]] std::vector<ui::MenuEntry> const& shown() const;
    /// Whether every entry on the path to the level shown is enabled.
    [[nodiscard]] bool levelEnabled() const;
    void showLevel(std::size_t highlighted);
    void enter(std::size_t index);
    void leave();

    ::core::tui::List* _list;
    std::size_t _top = 0;  ///< The first entry shown, as of the last frame.
    std::vector<ui::MenuEntry> _entries;
    std::vector<std::size_t> _path;
    std::function<void(std::vector<std::size_t>)> _onActivate;
};

/// Menu, button style: one row `[label ▾]`, or for an icon-only trigger its icon's glyph (`[⋯]` for `more`) or else
/// its accessible name. Enter, Space, Down or a click opens the entries as a list overlay below the trigger (above
/// it, when there is more room there), which takes the focus and drills into submenus as a bar-style menu does:
/// Right, Enter, Space or a click opens one, Left or Backspace goes up. Choosing an entry, Esc, or the focus leaving
/// closes the list and hands the focus back to the trigger; Tab closes it and leaves the key to the frontend. A
/// separator is a `─` row the cursor skips. Like the dropdown select, the list opens only from a trigger drawn in the
/// last frame, and closes when the user can no longer reach the menu.
class MenuButtonImpl final : public TuiWidget<ui::MenuWidget>, private OverlayListClient {
public:
    explicit MenuButtonImpl(Context& context) : TuiWidget{context}, _popup{*this, *this} { adopt(makeView(*this)); }

    /// Replaces the entries; an open list keeps the level shown while it still exists, and closes when there are none.
    void setItems(std::vector<ui::MenuEntry> const& entries) override;
    void setTrigger(ui::MenuTrigger const& trigger) override;
    void setOnActivate(std::function<void(std::vector<std::size_t>)> onActivate) override;
    [[nodiscard]] bool wantsFocus() const override { return true; }
    /// The trigger's label.
    [[nodiscard]] std::string probeText() const override { return _trigger.label; }
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    /// The click of a press that closed the open list does not open it again.
    [[nodiscard]] bool pressEnded() override { return _popup.takeClosedByPress(); }
    void closePopup() override { _popup.close(); }
    [[nodiscard]] ::core::tui::Component const* openPopup() const override { return _popup.openList(); }
    /// Whether the entry list is open.
    [[nodiscard]] bool isOpen() const noexcept { return _popup.isOpen(); }
    /// The path of the level the list shows, an index per level from the top; empty at the top.
    [[nodiscard]] std::vector<std::size_t> const& level() const noexcept { return _path; }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    /// What the trigger shows between its brackets.
    [[nodiscard]] std::string triggerText() const;
    /// Opens the list at the top level; whether it is open and has the focus afterwards.
    bool open();
    /// Opens the submenu of, or chooses, the entry at @p index of the level shown. Choosing may destroy this menu.
    void pick(std::size_t index);
    void enter(std::size_t index);
    void leave();
    /// Gives the list the level shown, highlighting @p highlighted.
    void fillPopup(std::size_t highlighted);
    /// The trigger's row, which the list hangs from.
    [[nodiscard]] ::core::tui::Rect anchor() const;
    [[nodiscard]] bool triggerDrawn() const;

    void overlayPick(std::size_t index) override { pick(index); }
    /// Right opens the highlighted entry's submenu; Left or Backspace goes up a level.
    [[nodiscard]] std::optional<::core::tui::EventResult> overlayKey(::core::tui::KeyEvent const& key,
                                                                     std::size_t highlighted) override;
    /// As wide as the widest entry of any level and the marker before it, or as the trigger.
    [[nodiscard]] int overlayWidth() const override;
    [[nodiscard]] bool overlayAnchored() const override { return triggerDrawn(); }
    void overlayClosed() override { _path.clear(); }

    std::vector<ui::MenuEntry> _entries;
    std::vector<std::size_t> _path;
    std::function<void(std::vector<std::size_t>)> _onActivate;
    ui::MenuTrigger _trigger;
    /// Last, so the list closes while the rest of the menu still stands.
    OverlayList _popup;
};

/// A menu's entries shown as an overlay list for a widget that is not a menu (a table's header): it opens below an
/// anchor the owner names (above it when there is more room there), takes the focus, and drills into submenus as a
/// button-style menu's list does. Choosing an entry, Esc, or the focus leaving closes it and hands the focus back to
/// the owner; Tab closes it and leaves the key to the frontend. While open, the owner is in `Context::popups`, and
/// answers `closePopup` and `openPopup` from `close` and `list`.
class MenuPopup final : private OverlayListClient {
public:
    explicit MenuPopup(WidgetBase& owner) : _owner{&owner}, _list{owner, *this} {}

    /// Opens @p entries at the top level below @p anchor, in screen cells; @p onChoose gets the chosen entry's path.
    /// Whether the list is open and has the focus afterwards: none opens without entries, or without room.
    bool open(std::vector<ui::MenuEntry> entries, ::core::tui::Rect anchor,
              std::function<void(std::vector<std::size_t>)> onChoose);
    /// Closes the list, running no handler.
    void close() { _list.close(); }
    /// Puts the open list beside @p anchor, where that is not where it was opened.
    void place(::core::tui::Rect anchor);
    [[nodiscard]] bool isOpen() const noexcept { return _list.isOpen(); }
    /// The open list, or null.
    [[nodiscard]] ::core::tui::Component const* list() const noexcept { return _list.openList(); }
    /// The entries the list was opened with.
    [[nodiscard]] std::vector<ui::MenuEntry> const& entries() const noexcept { return _entries; }

private:
    /// Opens the submenu of, or chooses, the entry at @p index of the level shown. Choosing may destroy the owner.
    void pick(std::size_t index);
    void enter(std::size_t index);
    void leave();
    void fill(std::size_t highlighted);

    void overlayPick(std::size_t index) override { pick(index); }
    /// Right opens the highlighted entry's submenu; Left or Backspace goes up a level.
    [[nodiscard]] std::optional<::core::tui::EventResult> overlayKey(::core::tui::KeyEvent const& key,
                                                                     std::size_t highlighted) override;
    /// As wide as the widest entry of any level and the marker before it.
    [[nodiscard]] int overlayWidth() const override;
    [[nodiscard]] bool overlayAnchored() const override { return _owner->view().screen() != nullptr; }
    void overlayClosed() override { _path.clear(); }

    WidgetBase* _owner;
    std::vector<ui::MenuEntry> _entries;
    std::vector<std::size_t> _path;
    std::function<void(std::vector<std::size_t>)> _onChoose;
    ::core::tui::Rect _anchor{};
    /// Last, so the list closes while the rest of the popup still stands.
    OverlayList _list;
};

/// Tabs: a bar above the body. Left and Right while the tabs hold the focus select the previous and the next tab,
/// and a click on a tab's label selects it and focuses the tabs; a key a focused page widget leaves, and a press on
/// the body, leave the tabs alone.
///
/// The children are the page slots the mount makes, in the order their tabs were first shown, stacked; the mount
/// hides every page but the selected one through its own visible flag, so `setSelected` moves the bar's highlight
/// only. A selection past the last tab highlights none, and Right then selects the first, Left the last.
///
/// A bar narrower than its labels scrolls: it draws whole labels from a first visible one, which painting moves so
/// the highlighted label fits, with `‹` at the start and `›` at the end while labels are cut there. A click on a label
/// maps through that offset, and a click on `‹` or `›` selects the previous or next tab, as Left and Right do.
///
/// A hidden bar gives its row to the body and takes no focus: there is no strip to choose a tab on.
class TabsImpl final : public TuiContainer<ui::TabsWidget> {
public:
    explicit TabsImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setTabs(std::vector<std::string> const& tabs) override;
    void setSelected(std::size_t index) override;
    void setOnSelect(std::function<void(std::size_t)> onSelect) override;
    void setBarShown(bool shown) override;
    /// Stored, not drawn: the markers reach every tab.
    void setMoreLabel(std::string_view label) override { _moreLabel = label; }
    /// The tabs start the step's columns in from the leading edge, and the pages are padded by the step's rows and
    /// columns.
    void setInset(int inset) override;
    /// The pages are padded by the step's rows and columns in place of the inset's.
    void setPageInset(int inset) override;
    /// The terminal draws nothing for a surface: the strip's surface is not inverted.
    void setStripSurface(std::string_view surface) override { static_cast<void>(surface); }
    /// Each page pads its own content by the page inset's columns and rows.
    [[nodiscard]] ::core::tui::Size pageInsets() const override {
        return {.width = _pageColumns, .height = _pageRows};
    }
    [[nodiscard]] bool wantsFocus() const override { return _barShown; }
    [[nodiscard]] bool focusesOnPress() const override { return false; }
    /// The label of the highlighted tab; empty when none is.
    [[nodiscard]] std::string probeText() const override;
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    [[nodiscard]] std::string labelText(std::size_t index) const;
    [[nodiscard]] int labelsWidth(std::size_t first, std::size_t last) const;
    void scrollToSelected(int width);
    void select(std::size_t index);

    std::string _moreLabel = "More";
    int _insetRows = 0;
    int _insetColumns = 0;
    // The pages' padding: the inset's until a page inset is given.
    int _pageRows = 0;
    int _pageColumns = 0;
    bool _pageInsetGiven = false;

    // The columns a painted label or marker covers, and what a click there chooses: a label its own tab, a marker
    // the tab before or after the highlighted one (`step` -1 or 1).
    struct Span {
        int start = 0;
        int end = 0;
        std::size_t index = 0;
        int step = 0;
    };

    std::vector<std::string> _labels;
    std::size_t _selected = 0;
    // The first label the bar draws; moved by painting so the highlighted one fits.
    std::size_t _first = 0;
    // What the last paint drew, left to right, for clicks.
    std::vector<Span> _spans;
    std::function<void(std::size_t)> _onSelect;
    bool _barShown = true;
};

}  // namespace morph::tui::detail
