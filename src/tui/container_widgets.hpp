// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <core/tui/Canvas.hpp>
#include <core/tui/Component.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/Rect.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/tree.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "tui/context.hpp"
#include "tui/layout.hpp"
#include "tui/widget.hpp"

namespace morph::tui::detail {

/// The rows a column of @p children needs at least, @p gap apart: a stretching child's `minHeight` if it has one, else
/// what its own content needs at least, and any other's natural height.
[[nodiscard]] int leastColumnHeight(std::span<WidgetBase* const> children, int gap);

class StackImpl final : public TuiContainer<ui::StackWidget> {
public:
    StackImpl(Context& context, ui::Axis axis) : TuiContainer{context}, _axis{axis} { adopt(makeView(*this)); }
    void setGap(int gap) override;
    void setAlign(ui::Align align) override;
    void setJustify(ui::Justify justify) override;
    void setWrap(bool wrap) override;
    void setPadding(ui::Padding padding) override;
    /// From its first call the stack reserves its first column for the selection's bar, inside its leading padding
    /// when that has a column, else as one more column; the bar is `▌` in the list's selected-item style while
    /// selected. The column stays reserved while unselected, so the content does not move with the selection.
    void setSelected(bool selected) override;
    /// Draws no rule: a rule would take a row of its own and double a list's height, and its lines are already apart.
    void setDivided(bool divided) override { static_cast<void>(divided); }
    /// The stack pads its children by its container's `bleedColumns` besides its own padding, and a child that bleeds
    /// takes the stack's full width: the container lays the stack out over its whole span, past its padding.
    void setPassesBleed(bool passes) override;
    /// The terminal reads no dimension token, so a row of actions keeps the gap it was given.
    void setActionRow() override {}
    /// The terminal reads no dimension token, so its head bar keeps its rows.
    void setHeadBar(bool headBar) override { static_cast<void>(headBar); }
    [[nodiscard]] bool passesBleed() const noexcept override { return _passesBleed; }
    [[nodiscard]] ui::Axis axis() const noexcept { return _axis; }
    [[nodiscard]] std::optional<ui::Axis> arrangesAlong() const override { return _axis; }
    /// The gap in cells along the axis: the spacing step `setGap` was given, mapped by `layout::stepCells`.
    [[nodiscard]] int gap() const noexcept { return _gap; }
    /// The rows a column needs at least (`leastColumnHeight`) with its padding; zero for a row.
    [[nodiscard]] int leastHeight() const;
    /// Fixed main-axis extents, their gap and each cell's place, for a Table row, whose cells are then placed by
    /// their column rather than by the row's own alignment; an empty list returns the row to the solver and its own
    /// alignment.
    void setColumnLayout(std::vector<int> extents, int gap, std::vector<CellPlace> places);
    /// One slot per child, in order, for a row of a table whose columns the mount lays out: each child is placed in
    /// its slot whatever the others, and a child with no slot, or one of width 0, is given no area. An empty list
    /// returns the row to `setColumnLayout`'s extents.
    void setCellSlots(std::vector<CellSlot> slots);
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;
    /// Along a row the shown children's content minimums with the gaps and the padding, across a column the largest
    /// with the padding; zero while no child has a content minimum, and for a table row, which its table places.
    [[nodiscard]] int measureContentMinimum() const override;

private:
    /// The shown children's places along their lines when the row is @p width cells wide, and each line's height.
    struct WrappedLines {
        std::vector<WidgetBase const*> shown;
        layout::WrapPlan plan;
        std::vector<int> lineHeights;
    };
    [[nodiscard]] WrappedLines wrappedLines(int width) const;
    /// The natural size and the children's places inside the padding.
    [[nodiscard]] ::core::tui::Size innerNaturalSize() const;
    [[nodiscard]] std::vector<::core::tui::Rect> innerAreas(::core::tui::Size size) const;
    /// The columns between the stack's leading edge and its children: the padding, or one for the selection's bar
    /// when the padding has none.
    [[nodiscard]] int leadingColumns() const noexcept {
        return _selectable ? std::max(_paddingColumns, 1) : _paddingColumns;
    }

    ui::Axis _axis;
    int _paddingRows = 0;
    int _paddingColumns = 0;
    /// Whether the stack was told `setSelected`, and what it was told last.
    bool _selectable = false;
    bool _selected = false;
    bool _passesBleed = false;
    int _gap = 0;
    int _gapStep = 0;
    bool _wrap = false;
    /// The width the row was last drawn at; a wrapping row's height is its lines' at this width.
    int _drawnWidth = 0;
    std::vector<int> _extents;
    std::vector<CellPlace> _places;
    std::vector<CellSlot> _slots;
    int _extentGap = 0;
    ui::Align _align = ui::Align::Stretch;
    ui::Justify _justify = ui::Justify::Start;
};

/// Grid: equal columns, or columns sized by their tracks; cells row-major, a cell spanning several columns. A hidden
/// child leaves no cell: the cells after it move up one place, as a null cell of the view tree leaves none. Across a
/// track, a cell placed at its natural width (`placedAcrossColumn`) sits at the track's start, centre or end.
class GridImpl final : public TuiContainer<ui::GridWidget> {
public:
    explicit GridImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setColumns(int columns) override;
    void setTracks(std::vector<ui::GridTrack> const& tracks) override;
    /// The columns shown are as many as fit @p units cells each, at most the column count; the natural height is that
    /// of the grid at the width it was last drawn at, so a grid whose columns drop pushes its siblings down one frame
    /// after its width changes.
    void setMinColumnWidth(int units) override;
    void setGap(int gap) override;
    /// Throws std::logic_error when @p child is not one of this grid's children.
    void setSpan(ui::Widget& child, int span) override;
    void setAlign(ui::Align align) override;
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;
    void childForgotten(WidgetBase& child) override;

private:
    [[nodiscard]] int spanOf(WidgetBase const* child) const;
    [[nodiscard]] std::vector<layout::GridCell> cellsOf(std::span<WidgetBase* const> shown) const;
    /// The plan of the shown cells in @p width: equal columns, or the tracks' widths.
    [[nodiscard]] layout::GridPlan planOf(std::span<WidgetBase* const> shown, int width) const;
    /// How many equal columns are drawn in @p width: the column count, fewer while `minColumnWidth` is set and the
    /// width holds fewer of them, and at least one.
    [[nodiscard]] int shownColumns(int width) const;
    /// One stack item per track, a content track's natural width its widest one-track cell's.
    [[nodiscard]] std::vector<layout::Item> trackItems(std::span<WidgetBase* const> shown) const;

    int _columns = 1;
    int _minColumnWidth = 0;
    /// The width the grid was last drawn at; its natural height is computed at it while `_minColumnWidth` is set.
    int _drawnWidth = 0;
    std::vector<ui::GridTrack> _tracks;
    int _columnGap = 0;
    int _rowGap = 0;
    ui::Align _align = ui::Align::Stretch;
    std::unordered_map<WidgetBase const*, int> _spans;
};

/// Panel: a box with a title around its children, inset by padding; a collapsible panel folds to its title line.
///
/// Collapsing hides the children, so they neither draw nor take input; the panel itself, focusable while
/// collapsible, toggles on Enter or Space while it holds the focus, and on a click on its title line, which also
/// focuses it. A press elsewhere on the panel that no child takes leaves the focus where it was. Collapsing a panel
/// that holds the focus inside moves the focus to the panel, or clears it when the panel cannot take it.
class PanelImpl final : public TuiContainer<ui::PanelWidget> {
public:
    explicit PanelImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setTitle(std::string_view title) override;
    void setHeader(ui::Widget& header) override;
    void setPadding(int padding) override;
    void setCollapsible(bool collapsible) override;
    void setCollapsed(bool collapsed) override;
    void setOnToggle(std::function<void(bool)> onToggle) override;
    [[nodiscard]] bool wantsFocus() const override { return _collapsible; }
    [[nodiscard]] bool focusesOnPress() const override { return false; }
    [[nodiscard]] std::string probeText() const override { return _title; }
    [[nodiscard]] bool letsChildrenAct() const override { return !_collapsed; }
    [[nodiscard]] bool letsChildAct(WidgetBase const& child) const override {
        return !_collapsed || &child == _header;
    }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    [[nodiscard]] int bleedColumns() const override { return _paddingColumns; }
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;
    /// The widest content minimum of the body, with the padding and the frame; zero while the body has none.
    [[nodiscard]] int measureContentMinimum() const override;
    void childAttached(WidgetBase& child) override;
    void childForgotten(WidgetBase& child) override;

private:
    [[nodiscard]] std::string heading() const;
    // The children other than the header, in stacking order.
    [[nodiscard]] std::vector<WidgetBase*> body() const;
    void syncChildren();

    std::string _title;
    // Placed in-flow above the body, since the terminal has no floating/area concept to draw it beside the title.
    WidgetBase* _header = nullptr;
    int _paddingRows = 0;
    int _paddingColumns = 0;
    bool _collapsible = false;
    bool _collapsed = false;
    std::function<void(bool)> _onToggle;
};

/// What a Scroll is, and a scrollable Slot while it scrolls: a viewport onto its content, which is laid
/// out at its natural extent along the scroll's axis (at least the viewport's) and at the viewport's across it, and
/// drawn moved back by the scroll position.
///
/// A widget scrolled wholly out of view is given no area, so it neither draws nor takes a click; one scrolled partly
/// out of view draws the part that shows (see `WidgetBase::render`). Whenever the focus moves to a widget inside, or
/// that widget's place in the content or the view's size changes (new content, a resized terminal), the scroll
/// brings it into view, its top edge first when it is taller than the view. The wheel and the keys may move the view
/// away from it until then. The wheel moves the view one
/// cell, and is left to whatever lies around the scroll when the view cannot move that way.
///
/// While nothing inside can take the focus (read-only content), the scroll takes it itself, so the keyboard reaches
/// it. Up and Down (Left and Right across a horizontal scroll) move the view one cell, PageUp and PageDown one view
/// less a cell, Home and End to either end; they work too when they bubble up from a focused widget inside that
/// leaves them, and like the wheel they are left to the scroll's surroundings when the view cannot move.
class ScrollViewport {
public:
    explicit ScrollViewport(ui::Axis axis) noexcept : _axis{axis} {}
    /// The axis it scrolls along.
    [[nodiscard]] ui::Axis axis() const noexcept { return _axis; }
    /// Where @p owner's children go in a view of @p size, moved back by the scroll position.
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(ContainerBase const& owner, ::core::tui::Size size) const;
    /// Whether @p owner takes the focus itself: while nothing inside it can.
    [[nodiscard]] static bool wantsFocus(ContainerBase const& owner);
    /// Lays @p owner's children out for the frame @p canvas is, following the focus.
    void paint(ContainerBase const& owner, ::core::tui::Canvas& canvas);
    /// Follows the focus in a view of @p viewport and keeps the view within the content, for `childAreas` to say where
    /// the children go.
    void settle(ContainerBase const& owner, ::core::tui::Size viewport);
    /// Moves the view on a scrolling key; whether it moved.
    [[nodiscard]] ::core::tui::EventResult key(ContainerBase const& owner, ::core::tui::KeyEvent const& key);
    /// Moves the view a cell per notch; whether it moved.
    [[nodiscard]] bool wheel(ContainerBase const& owner, int delta);
    /// Moves a vertical view so that row @p row of @p inner, a widget inside @p owner, is in it, and counts the move
    /// as having followed the focus, so the next frame does not undo it. Returns the line of the view the row is on;
    /// nothing when @p inner is not inside or the view scrolls sideways.
    std::optional<int> revealRow(ContainerBase const& owner, WidgetBase const& inner, int row);

private:
    /// The size the content of @p owner asks for, without the owner's padding.
    [[nodiscard]] ::core::tui::Size contentSize(ContainerBase const& owner) const;
    /// Where the children go at scroll position 0, for a viewport of @p viewport.
    [[nodiscard]] std::vector<::core::tui::Rect> contentAreas(ContainerBase const& owner,
                                                              ::core::tui::Size viewport) const;
    /// Where the widget owning the focused view lies in the content at scroll position 0, as far as the containers
    /// on the way to it say; nothing when the focus is not inside.
    [[nodiscard]] std::optional<::core::tui::Rect> focusedArea(ContainerBase const& owner,
                                                               ::core::tui::Size viewport) const;
    /// The same of @p inner, whatever has the focus.
    [[nodiscard]] std::optional<::core::tui::Rect> areaInside(ContainerBase const& owner, ::core::tui::Size viewport,
                                                              WidgetBase const* inner) const;
    /// Moves the view to the focused widget inside when it, its place in the content or the view's size changed
    /// since the scroll last followed it.
    void followFocus(ContainerBase const& owner, ::core::tui::Size viewport);
    /// Moves the view by @p cells along the axis, within the content; whether it moved.
    bool scrollBy(ContainerBase const& owner, int cells);

    ui::Axis _axis;
    int _offset = 0;                    ///< The scroll position: content cells before the view.
    int _extent = 0;                    ///< The content's extent along the axis, as of the last frame.
    int _viewport = 0;                  ///< The view's extent along the axis, as of the last frame.
    ::core::tui::Size _viewportSize{};  ///< The view's size, as of the last frame.

    /// What the scroll last followed.
    struct Followed {
        /// The focused view, compared by address only: it may be gone by the next frame.
        ::core::tui::Component const* view = nullptr;
        ::core::tui::Rect area{};      ///< Where its widget lay in the content.
        ::core::tui::Size viewport{};  ///< The view's size then.
        std::optional<int> row;        ///< The widget's row in use, where it has one (`WidgetBase::focusRow`).

        bool operator==(Followed const&) const = default;
    };
    /// The focus as it is now, seen from a view of @p viewport.
    [[nodiscard]] Followed followed(ContainerBase const& owner, ::core::tui::Size viewport) const;

    Followed _followed;
};

class ScrollImpl final : public TuiContainer<ui::ScrollWidget> {
public:
    ScrollImpl(Context& context, ui::Axis axis) : TuiContainer{context}, _scroller{axis} { adopt(makeView(*this)); }
    [[nodiscard]] ui::Axis axis() const noexcept { return _scroller.axis(); }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    [[nodiscard]] bool wantsFocus() const override;
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    [[nodiscard]] bool wheel(int delta) override;
    std::optional<int> revealRow(WidgetBase const& inner, int row) override {
        return _scroller.revealRow(*this, inner, row);
    }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    ScrollViewport _scroller;
};

/// The slot a Switch case or a Tabs page mounts into: its children stacked vertically, no gap. A scrollable one whose
/// content is taller than it is a vertical `ScrollViewport` over them: it follows the focus, takes the arrows, PageUp
/// and PageDown, Home and End and the wheel, and takes the focus itself while nothing inside can; content that fits
/// does not scroll and is no Tab stop. A child that stretches down fills the slot, which then does not scroll, unless
/// the child's `minHeight` is more than the slot's height: the slot then scrolls the child at that height. A tab page
/// pads its content by its tabs node's page inset inside the scroll, and a child that bleeds takes the slot's whole
/// width.
class SlotImpl final : public TuiContainer<ui::SlotWidget> {
public:
    explicit SlotImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setScrollable(bool scrollable) override;
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    [[nodiscard]] bool wantsFocus() const override;
    [[nodiscard]] bool fillsScroll() const override { return true; }
    /// A tab page pads its own content by its tabs node's page inset; any other slot by nothing.
    [[nodiscard]] ::core::tui::Size contentInsets() const override;
    [[nodiscard]] int bleedColumns() const override { return contentInsets().width; }
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    [[nodiscard]] bool wheel(int delta) override;
    std::optional<int> revealRow(WidgetBase const& inner, int row) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    // Whether the slot scrolls when it is @p height tall: scrollable, and its content does not fit: a child that
    // stretches down is shorter than its `minHeight` (and the padding), or none stretches and the content is taller.
    [[nodiscard]] bool scrolls(int height) const;
    // The slot's height as of the last frame.
    [[nodiscard]] int height() const;

    bool _scrollable = false;
    ScrollViewport _scroller{ui::Axis::Vertical};
};

/// A popover: the rows of a panel that belongs to another widget, in flow where it is mounted while it is open and
/// nothing while it is closed. The terminal has no floating layer, so the panel takes room in its parent's column
/// instead of covering the content; it takes no focus of its own, and the parent's widgets handle Escape, so the
/// dismissal handler is kept for a caller and never called here.
class PopoverImpl final : public TuiContainer<ui::PopoverWidget> {
public:
    explicit PopoverImpl(Context& context) : TuiContainer{context} {
        adopt(makeView(*this));
        applyVisible(false);
    }
    void setOpen(bool open) override;
    /// The width is the parent's: a row of the terminal's column has no narrower box to draw in.
    void setWidth(int units) override { static_cast<void>(units); }
    void setOnDismiss(ui::Action onDismiss) override { _onDismiss = std::move(onDismiss); }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    ui::Action _onDismiss;
};

/// The overlay of a dialog or a drawer: a box with a border and a title over everything else, holding the children's
/// views; the widget's place in the tree is an empty anchor. A dialog's box is centred, a drawer's stands against
/// its side the screen's whole height.
///
/// The box (`frame()`, the container's `host()`) shows while the widget is open and the user could see it: the
/// widget and every container around it shown, and no dialog around it closed. One opened inside a closed one
/// therefore shows once that one opens, and then on top of it. The box on top is modal (`activeDialog`): Tab cycles
/// inside it, and neither the pointer nor a key reaches anything behind it.
///
/// Opening moves the focus inside, to the first focusable widget of the box on top, or to the box itself when it
/// holds none. Closing hands the focus back to the widget that had it when the box opened, when the focus was inside
/// or nowhere by then (the mount destroys the content before closing it, and the focused content clears the focus as
/// it goes), and that widget is still there and can take it; else to the first focusable widget of the box now on
/// top, or of the roots, and nowhere only when nothing can take it. A box that vanishes while the widget stays open
/// (it or a container around it hidden) hands the focus back the same way, and takes it again when it shows. Esc
/// inside the open, actionable box closes it and then calls `onDismiss`; no setter calls it.
///
/// A dialog drawn as a sheet fills the viewport; its top row draws `[dismissLabel]` before the title, and a press on
/// it dismisses as Esc does. Its footer, when it holds anything, takes the box's bottom rows.
///
/// The head note is drawn muted on the title's row against its right end, after which comes `[dismissLabel]` while
/// the close control is on and the box is not a sheet; a press on the control dismisses as Esc does. The footer note
/// is drawn muted on a row of its own at the bottom of the box, under the content and the footer.
///
/// Content taller than the rows the box has for it scrolls in them as a scrollable slot's does (`ScrollViewport`): the
/// view follows the focus, and the wheel and the scrolling keys move it, also while nothing inside takes the focus and
/// the box holds it. The title, the description, the footer and the footer note stand still.
class OverlayCore {
public:
    /// @param self The dialog or drawer this is the overlay of.
    /// @param side The drawer's side; none for a dialog.
    OverlayCore(ContainerBase& self, std::optional<ui::Side> side);
    ~OverlayCore();
    OverlayCore(OverlayCore const&) = delete;
    OverlayCore& operator=(OverlayCore const&) = delete;
    OverlayCore(OverlayCore&&) = delete;
    OverlayCore& operator=(OverlayCore&&) = delete;

    void setOpen(bool open);
    void setTitle(std::string_view title);
    /// The line under the title: drawn muted on the first row inside the frame, then a rule row, both above the
    /// content, which loses those two rows.
    void setDescription(std::string_view description);
    /// The description as runs, drawn on the same row; the accessible description is their joined characters.
    void setDescriptionSpans(std::vector<ui::TextSpan> const& spans);
    void setOnDismiss(ui::Action onDismiss) { _onDismiss = std::move(onDismiss); }
    void setSheet(bool sheet);
    void setDismissLabel(std::string_view label);
    void setHeadNote(std::string_view note);
    void setFooterNote(std::string_view note);
    void setCloseButton(bool shown);
    /// The footer, laid out on the box's bottom rows: content too tall for the box gives up its rows, never the
    /// footer's.
    void setFooter(WidgetBase const* footer) noexcept { _footer = footer; }
    /// Places the box beside a rectangle rather than centred: under it, or over it when there is no room below,
    /// clamped inside the screen. The anchor is read at every frame; a null one, or one that answers nothing, centres.
    /// @param anchor Answers the rectangle, in screen cells, or nothing.
    void setAnchor(std::function<std::optional<::core::tui::Rect>()> anchor) { _anchor = std::move(anchor); }
    /// Whether Esc inside the box closes it, as a dialog's does. A spotlight's card handles Esc itself.
    /// @param dismissible Whether Esc closes the box.
    void setDismissible(bool dismissible) noexcept { _dismissible = dismissible; }
    /// Closes the overlay and calls `onDismiss`, as Esc does.
    void dismiss();
    [[nodiscard]] std::string const& title() const noexcept { return _title; }
    [[nodiscard]] std::string const& description() const noexcept { return _description; }
    [[nodiscard]] ::core::tui::Component& frame() const noexcept { return *_frame; }
    /// What holds @p child's view: the box for the footer, and for the content the part of the box that clips it.
    [[nodiscard]] ::core::tui::Component& hostOf(WidgetBase const& child) const noexcept;
    /// The children but the footer.
    [[nodiscard]] std::vector<WidgetBase*> contentChildren() const;
    [[nodiscard]] bool isOpen() const noexcept { return _open; }
    /// Where the children go in a box of @p size, each in what holds it (`hostOf`).
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const;
    /// As `ContainerBase::revealRow`, while the content scrolls.
    std::optional<int> revealRow(WidgetBase const& inner, int row);
    /// Where the box shows, in screen cells.
    [[nodiscard]] ::core::tui::Point framePosition() const;
    static void followFrames(Context& context);

private:
    class Frame;
    class Body;
    /// The rows and columns of a box of @p size that its content has.
    [[nodiscard]] ::core::tui::Rect bodyArea(::core::tui::Size size) const;
    /// The rows the footer takes at the bottom of a box with @p rows for it and the content.
    [[nodiscard]] int footerHeight(int rows) const;
    /// Whether the content needs more rows than the @p height the box has for it.
    [[nodiscard]] bool scrolls(int height) const;
    /// Whether it scrolls as last drawn.
    [[nodiscard]] bool scrollsNow() const { return scrolls(_body->area().height); }
    [[nodiscard]] bool showsFrame() const;
    [[nodiscard]] ::core::tui::Size frameSize() const;
    /// The cells of a sheet's dismiss control in the box's top row: its first column and its width.
    [[nodiscard]] std::pair<int, int> dismissCells() const;
    /// Whether the title's row ends in a close control: asked for, and not a sheet, whose head holds one already.
    [[nodiscard]] bool hasCloseControl() const noexcept { return _closeButton && !_sheet; }
    /// The width of the dismiss control, `[label]`.
    [[nodiscard]] int closeControlWidth() const;
    /// The width the title row gives its trailing part: the note, then the close control, one cell apart.
    [[nodiscard]] int trailingWidth() const;
    /// The rows the footer note takes under the content: one while it is not empty.
    [[nodiscard]] int footerNoteRows() const noexcept { return _footerNote.empty() ? 0 : 1; }
    void paintFrame(::core::tui::Canvas& canvas);
    [[nodiscard]] ::core::tui::EventResult frameEvent(::core::tui::InputEvent const& event);
    /// @brief Scrolls the content by the wheel, and dismisses at a press on the title's control.
    /// @param mouse The event, relative to the box.
    void mouseEvent(::core::tui::MouseEvent const& mouse);
    [[nodiscard]] bool holdsFocus() const;
    void raiseNested();
    void returnFocusTo(WidgetBase* widget);
    void forgetRestore() noexcept;
    void markFramed();
    void regainFocus();
    void releaseFocus();
    void openFrame();
    void closeFrame();

    ContainerBase* _self;
    std::optional<ui::Side> _side;
    std::unique_ptr<::core::tui::Component> _frame;  ///< A Frame.
    std::unique_ptr<::core::tui::Component> _body;   ///< A Body, in the frame.
    ScrollViewport _scroller{ui::Axis::Vertical};
    std::string _title;
    std::string _description;
    std::vector<ui::TextSpan> _descriptionRuns;  ///< The description's runs; empty for a plain description.
    ui::Action _onDismiss;
    std::string _dismissLabel = "Close";
    std::string _headNote;
    std::string _footerNote;
    bool _closeButton = false;
    WidgetBase const* _footer = nullptr;
    bool _sheet = false;
    bool _open = false;
    bool _dismissible = true;
    std::function<std::optional<::core::tui::Rect>()> _anchor;
    bool _framed = false;  ///< Whether the box showed when last seen.
    WidgetBase* _restore = nullptr;
};

/// Dialog: an `OverlayCore` centred on the screen. Closed until opened.
/// An overlay's footer: its children in one row against the right edge, one cell apart. Empty, it takes no room. It
/// never scrolls.
class FooterImpl final : public TuiContainer<ui::SlotWidget> {
public:
    explicit FooterImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setScrollable(bool scrollable) override { static_cast<void>(scrollable); }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;
};

/// The footer of a dialog or drawer, made the first time it is asked for, and kept after the overlay's content:
/// content mounted again when the overlay reopens comes after it among the children, so each ask moves it last.
class OverlayFooter {
public:
    [[nodiscard]] ui::ContainerWidget& of(ContainerBase& overlay, OverlayCore& core);

private:
    std::unique_ptr<FooterImpl> _footer;
};

class DialogImpl final : public TuiContainer<ui::DialogWidget> {
public:
    explicit DialogImpl(Context& context) : TuiContainer{context}, _overlay{*this, std::nullopt} {
        adopt(makeView(*this));
    }
    ~DialogImpl() override { _overlay.setOpen(false); }
    DialogImpl(DialogImpl const&) = delete;
    DialogImpl& operator=(DialogImpl const&) = delete;
    DialogImpl(DialogImpl&&) = delete;
    DialogImpl& operator=(DialogImpl&&) = delete;

    void setOpen(bool open) override { _overlay.setOpen(open); }
    void setTitle(std::string_view title) override { _overlay.setTitle(title); }
    void setDescription(std::string_view description) override { _overlay.setDescription(description); }
    void setDescriptionSpans(std::vector<ui::TextSpan> const& spans) override { _overlay.setDescriptionSpans(spans); }
    [[nodiscard]] std::string accessibleDescription() const override { return _overlay.description(); }
    void setOnDismiss(ui::Action onDismiss) override { _overlay.setOnDismiss(std::move(onDismiss)); }
    void setSheet(bool sheet) override { _overlay.setSheet(sheet); }
    void setDismissLabel(std::string_view label) override { _overlay.setDismissLabel(label); }
    void setHeadNote(std::string_view note) override { _overlay.setHeadNote(note); }
    void setFooterNote(std::string_view note) override { _overlay.setFooterNote(note); }
    void setCloseButton(bool shown) override { _overlay.setCloseButton(shown); }
    [[nodiscard]] ui::ContainerWidget& footer() override { return _footer.of(*this, _overlay); }
    [[nodiscard]] std::string probeText() const override { return _overlay.title(); }
    [[nodiscard]] ::core::tui::Component& host() override { return _overlay.frame(); }
    [[nodiscard]] ::core::tui::Component& hostOf(WidgetBase const& child) override { return _overlay.hostOf(child); }
    [[nodiscard]] std::vector<WidgetBase*> scrolledChildren() const override { return _overlay.contentChildren(); }
    [[nodiscard]] bool fillsScroll() const override { return true; }
    std::optional<int> revealRow(WidgetBase const& inner, int row) override { return _overlay.revealRow(inner, row); }
    [[nodiscard]] bool letsChildrenAct() const override { return _overlay.isOpen(); }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override {
        return _overlay.childAreas(size);
    }
    [[nodiscard]] OverlayCore* overlay() override { return &_overlay; }
    [[nodiscard]] bool isOpen() const noexcept { return _overlay.isOpen(); }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override { return {.width = 0, .height = 0}; }

private:
    OverlayCore _overlay;
    OverlayFooter _footer;
};

/// Drawer: an `OverlayCore` against the side fixed at creation. Closed until opened.
class DrawerImpl final : public TuiContainer<ui::DrawerWidget> {
public:
    DrawerImpl(Context& context, ui::Side side) : TuiContainer{context}, _overlay{*this, side} {
        adopt(makeView(*this));
    }
    ~DrawerImpl() override { _overlay.setOpen(false); }
    DrawerImpl(DrawerImpl const&) = delete;
    DrawerImpl& operator=(DrawerImpl const&) = delete;
    DrawerImpl(DrawerImpl&&) = delete;
    DrawerImpl& operator=(DrawerImpl&&) = delete;

    void setOpen(bool open) override { _overlay.setOpen(open); }
    void setTitle(std::string_view title) override { _overlay.setTitle(title); }
    void setDescription(std::string_view description) override { _overlay.setDescription(description); }
    void setDescriptionSpans(std::vector<ui::TextSpan> const& spans) override { _overlay.setDescriptionSpans(spans); }
    [[nodiscard]] std::string accessibleDescription() const override { return _overlay.description(); }
    void setOnDismiss(ui::Action onDismiss) override { _overlay.setOnDismiss(std::move(onDismiss)); }
    void setDismissLabel(std::string_view label) override { _overlay.setDismissLabel(label); }
    void setHeadNote(std::string_view note) override { _overlay.setHeadNote(note); }
    void setFooterNote(std::string_view note) override { _overlay.setFooterNote(note); }
    void setCloseButton(bool shown) override { _overlay.setCloseButton(shown); }
    [[nodiscard]] ui::ContainerWidget& footer() override { return _footer.of(*this, _overlay); }
    [[nodiscard]] std::string probeText() const override { return _overlay.title(); }
    [[nodiscard]] ::core::tui::Component& host() override { return _overlay.frame(); }
    [[nodiscard]] ::core::tui::Component& hostOf(WidgetBase const& child) override { return _overlay.hostOf(child); }
    [[nodiscard]] std::vector<WidgetBase*> scrolledChildren() const override { return _overlay.contentChildren(); }
    [[nodiscard]] bool fillsScroll() const override { return true; }
    std::optional<int> revealRow(WidgetBase const& inner, int row) override { return _overlay.revealRow(inner, row); }
    [[nodiscard]] bool letsChildrenAct() const override { return _overlay.isOpen(); }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override {
        return _overlay.childAreas(size);
    }
    [[nodiscard]] OverlayCore* overlay() override { return &_overlay; }
    [[nodiscard]] bool isOpen() const noexcept { return _overlay.isOpen(); }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override { return {.width = 0, .height = 0}; }

private:
    OverlayCore _overlay;
    OverlayFooter _footer;
};

/// A guided tour's spotlight: an `OverlayCore` box holding the card, placed under the target's drawn rectangle, or
/// over it when there is no room below; the target is drawn in reverse video and nothing is dimmed. Like a dialog the
/// box is modal and takes the focus when it opens, except that the target still takes presses and keys, and on a
/// waiting step Tab reaches the target after the card. Esc is the card's to handle.
class SpotlightImpl final : public TuiContainer<ui::SpotlightWidget> {
public:
    explicit SpotlightImpl(Context& context);
    ~SpotlightImpl() override;
    SpotlightImpl(SpotlightImpl const&) = delete;
    SpotlightImpl& operator=(SpotlightImpl const&) = delete;
    SpotlightImpl(SpotlightImpl&&) = delete;
    SpotlightImpl& operator=(SpotlightImpl&&) = delete;

    void setOpen(bool open) override;
    void setTarget(std::optional<std::string> testId) override;
    [[nodiscard]] bool targetShown() const override { return _ringed != nullptr; }
    void setOnTargetShownChanged(std::function<void(bool)> handler) override { _onChanged = std::move(handler); }
    void setTargetFocusable(bool focusable) override { _targetFocusable = focusable; }
    void targetsChanged() override { resolve(); }
    [[nodiscard]] bool isOpenSpotlight() const override { return _overlay.isOpen(); }
    [[nodiscard]] WidgetBase* tabTarget() const override { return _targetFocusable ? _ringed : nullptr; }
    [[nodiscard]] WidgetBase const* passesThrough() const override { return _ringed; }
    [[nodiscard]] bool placementStale() const override { return _overlay.isOpen() && anchorRect() != _placedBy; }
    /// The widget it rings now, or null.
    [[nodiscard]] WidgetBase const* ringed() const noexcept { return _ringed; }
    [[nodiscard]] ::core::tui::Component& host() override { return _overlay.frame(); }
    [[nodiscard]] ::core::tui::Component& hostOf(WidgetBase const& child) override { return _overlay.hostOf(child); }
    [[nodiscard]] std::vector<WidgetBase*> scrolledChildren() const override { return _overlay.contentChildren(); }
    [[nodiscard]] bool fillsScroll() const override { return true; }
    std::optional<int> revealRow(WidgetBase const& inner, int row) override { return _overlay.revealRow(inner, row); }
    [[nodiscard]] bool letsChildrenAct() const override { return _overlay.isOpen(); }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override {
        return _overlay.childAreas(size);
    }
    [[nodiscard]] OverlayCore* overlay() override { return &_overlay; }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override { return {.width = 0, .height = 0}; }

private:
    // Picks the target again: the first widget carrying the test id, in creation order, that is displayed and is not
    // inside the card.
    void resolve();
    // The rectangle the target is drawn in, or nothing while none is shown or it has not been drawn yet.
    [[nodiscard]] std::optional<::core::tui::Rect> anchorRect() const;

    OverlayCore _overlay;
    // The rectangle the box was last placed by; `placementStale` compares it with where the target is drawn now.
    std::optional<::core::tui::Rect> _placedBy;
    std::optional<std::string> _target;
    WidgetBase* _ringed = nullptr;
    bool _targetFocusable = false;
    bool _resolving = false;
    std::function<void(bool)> _onChanged;
};

/// A tree: its children stacked vertically, each indented by its row's depth and led by `▸` (closed), `▾` (open) or a
/// blank. One tab stop: the keys of `ui::treeStep` act on the focused row, which is drawn in the focus style while the
/// tree has the focus and in the selected-item style when it is selected. A press on a row's disclosure mark opens or
/// closes it; a press elsewhere on the row focuses and selects it. Nothing changes until the application sets the
/// rows again.
class TreeImpl final : public TuiContainer<ui::TreeWidget> {
public:
    explicit TreeImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setRows(std::vector<ui::TreeRow> const& rows) override;
    void setSelected(std::optional<ui::Key> const& key) override;
    void setLabel(std::string_view label) override { _label = std::string{label}; }
    void setMovable(bool movable) override { _movable = movable; }
    void setOnToggle(std::function<void(ui::Key, bool)> onToggle) override { _onToggle = std::move(onToggle); }
    void setOnSelect(std::function<void(ui::Key)> onSelect) override { _onSelect = std::move(onSelect); }
    void setOnMove(std::function<void(ui::Key, ui::Key, ui::DropPosition)> onMove) override {
        _onMove = std::move(onMove);
    }
    /// The focused row's first line.
    [[nodiscard]] std::optional<int> focusRow() const override;
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] bool focusesOnPress() const override { return false; }
    [[nodiscard]] std::string probeText() const override { return _label; }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    /// The columns a row's disclosure mark and the gap after it take, with its indent.
    [[nodiscard]] static int prefixOf(ui::TreeRow const& row) noexcept { return (2 * row.depth) + 2; }
    [[nodiscard]] std::optional<std::size_t> focusedIndex() const;
    /// Carries out what a key does, handlers last: any of them may destroy the tree.
    void apply(ui::TreeStep const& step);
    /// Asks each scroll around the tree to bring row @p index into view: a scroll follows the tree as one widget,
    /// whichever of its rows has the focus.
    void revealRowAt(std::size_t index);

    std::vector<ui::TreeRow> _rows;
    std::optional<ui::Key> _selected;
    std::optional<ui::Key> _focused;
    std::string _label;
    bool _movable = false;
    std::function<void(ui::Key, bool)> _onToggle;
    std::function<void(ui::Key)> _onSelect;
    std::function<void(ui::Key, ui::Key, ui::DropPosition)> _onMove;
};

}  // namespace morph::tui::detail
