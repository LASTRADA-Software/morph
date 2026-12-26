// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <core/tui/Canvas.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/Rect.hpp>
#include <cstddef>
#include <functional>
#include <morph/ui/backend.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui/widget.hpp"

namespace morph::tui::detail {

/// Collapsible: a title row, `▾ title` while open and `▸ title` while closed, with the header child beside the
/// title, and the other children stacked below it while open. It takes the focus; Enter or Space while it has it, or
/// a click on the title, opens or closes it and calls `onToggle` with the state asked for. While it is closed its
/// body is hidden and takes no input; the header stays shown and live.
class CollapsibleImpl final : public TuiContainer<ui::CollapsibleWidget> {
public:
    explicit CollapsibleImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setTitle(std::string_view title) override;
    void setHeader(ui::Widget& header) override;
    void setOpen(bool open) override;
    void setOnToggle(std::function<void(bool)> onToggle) override { _onToggle = std::move(onToggle); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] bool focusesOnPress() const override { return false; }
    [[nodiscard]] std::string probeText() const override { return _title; }
    [[nodiscard]] bool letsChildrenAct() const override { return _open; }
    [[nodiscard]] bool letsChildAct(WidgetBase const& child) const override { return _open || &child == _header; }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    void click(::core::tui::Point cell) override;
    [[nodiscard]] bool isOpen() const noexcept { return _open; }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;
    void childAttached(WidgetBase& child) override;
    void childForgotten(WidgetBase& child) override;

private:
    [[nodiscard]] std::string heading() const;
    [[nodiscard]] int headRows() const;
    [[nodiscard]] std::vector<WidgetBase*> body() const;
    void syncChildren();

    std::string _title;
    WidgetBase* _header = nullptr;
    bool _open = true;
    std::function<void(bool)> _onToggle;
};

/// Splitter: the panes along its axis, a handle (`│` between side-by-side panes, `─` between stacked ones) after
/// each but the last. Dragging a handle with the pointer moves it, showing the new sizes as it goes; the release
/// calls `onResize` with every pane's size. A pane is at least one cell.
class SplitterImpl final : public TuiContainer<ui::SplitterWidget> {
public:
    SplitterImpl(Context& context, ui::Axis axis) : TuiContainer{context}, _axis{axis} { adopt(makeView(*this)); }
    void setSizes(std::vector<int> const& sizes) override;
    void setOnResize(std::function<void(std::vector<int>)> onResize) override { _onResize = std::move(onResize); }
    [[nodiscard]] bool takesPress() const override { return true; }
    /// The handles are one stop, after what the panes hold, so a new screen's focus starts in a pane.
    [[nodiscard]] bool wantsFocus() const override { return shownPanes().size() > 1; }
    [[nodiscard]] bool focusesLast() const override { return true; }
    [[nodiscard]] bool focusesOnPress() const override { return false; }
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;
    void pressAt(::core::tui::Point cell) override;
    void dragTo(::core::tui::Point cell) override;
    [[nodiscard]] bool pressEnded() override;
    /// Every shown pane's extent along the axis, as last laid out.
    [[nodiscard]] std::vector<int> const& extents() const noexcept { return _extents; }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    [[nodiscard]] std::vector<int> layoutExtents(int total) const;
    [[nodiscard]] std::vector<int> extentsBySizing(int total) const;
    [[nodiscard]] std::vector<int> extentsBySizes(int room) const;
    static void evenOutShares(std::vector<layout::Item> const& items, std::vector<std::size_t> const& sharing,
                              std::vector<int>& extents);
    [[nodiscard]] layout::Bounds boundsOfPane(WidgetBase const& pane) const;
    /// The panes on show, in order: a hidden one takes no room and has no handle. Every index of `_extents` and of
    /// `_dragging` is a place in this list.
    [[nodiscard]] std::vector<WidgetBase*> shownPanes() const;
    /// The sizes asked for of the panes on show; empty when none, or not one for each pane, is asked for.
    [[nodiscard]] std::vector<int> shownSizes() const;
    [[nodiscard]] WidgetBase const* paneAt(std::size_t index) const;
    [[nodiscard]] int along(::core::tui::Point cell) const noexcept;
    /// Gives the pane before handle @p index @p wanted cells, within both panes' bounds; whether that moved it.
    bool moveHandle(std::size_t index, int wanted);

    ui::Axis _axis;
    std::vector<int> _sizes;
    mutable std::vector<int> _extents;  ///< The shown panes' extents as last laid out.
    std::optional<std::size_t> _dragging;
    std::size_t _handle = 0;  ///< The handle the keys move.
    bool _moved = false;
    std::function<void(std::vector<int>)> _onResize;
};

/// Drop zone: its children stacked, or `Drop files here` while it has none, in a dashed frame. A terminal reports a
/// file dragged onto it as the file's path pasted, so the zone takes the focus, and a paste while it has it is a
/// drop: the pasted text read as paths (`parsePastedPaths`). A drop with a file outside the accepted extensions, or
/// with several files when only one is taken, is refused whole.
class DropZoneImpl final : public TuiContainer<ui::DropZoneWidget> {
public:
    explicit DropZoneImpl(Context& context) : TuiContainer{context} { adopt(makeView(*this)); }
    void setAccept(std::vector<std::string> const& extensions) override { _accept = extensions; }
    void setMultiple(bool multiple) override { _multiple = multiple; }
    void setOnDrop(std::function<void(std::vector<std::string>)> onDrop) override { _onDrop = std::move(onDrop); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] bool focusesOnPress() const override { return true; }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult paste(std::string_view text) override;
    /// Applies the rules to a drop of @p paths and calls `onDrop` when it takes it. The handler may destroy the zone.
    void drop(std::vector<std::string> paths);

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    [[nodiscard]] bool takes(std::string_view path) const;

    std::vector<std::string> _accept;
    bool _multiple = false;
    std::function<void(std::vector<std::string>)> _onDrop;
};

/// A page region: its children stacked vertically in the rectangle its page gives it. The rectangle clips them; a
/// region whose content does not fit draws `…` at the end of the last row of its rectangle.
class PageRegionImpl final : public TuiContainer<ui::PageRegionWidget> {
public:
    PageRegionImpl(Context& context, ui::RegionGeometry const& geometry);
    /// The region's place on its sheet.
    [[nodiscard]] ui::RegionGeometry const& geometry() const noexcept { return _geometry; }
    /// The rows the content asks for.
    [[nodiscard]] int contentRows() const;
    /// Whether the page found the content not to fit; the page tells it before it paints.
    void setOverflow(bool overflow) noexcept { _overflow = overflow; }
    [[nodiscard]] bool overflow() const noexcept { return _overflow; }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    ui::RegionGeometry _geometry;
    std::unique_ptr<::core::tui::Component> _mark;  ///< The `…` over the last cell; no area while the content fits.
    bool _overflow = false;
};

/// A page: a sheet at the typewriter pitch (`ui::CellPitch{10, 6}`: 10 columns and 6 rows to 25.4 mm), drawn inside a
/// one-cell frame, its regions at `ui::toCells` of their rectangles. It does not scale. A viewport narrower than the
/// frame shows the sheet's left part and pans horizontally: it takes the focus itself while nothing inside can,
/// and Left, Right, Home and End move the view; while a widget inside takes the focus the view follows it.
class PageImpl final : public TuiContainer<ui::PageWidget> {
public:
    PageImpl(Context& context, ui::PageGeometry const& geometry) : TuiContainer{context}, _geometry{geometry} {
        adopt(makeView(*this));
    }
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    [[nodiscard]] bool wantsFocus() const override;
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    /// The columns the view is moved right by.
    [[nodiscard]] int pan() const noexcept { return _pan; }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    /// Each region's cells and whether its content overflows, in the sheet's own cells (the sheet's top-left corner is
    /// (0, 0)).
    struct Placed {
        ::core::tui::Rect area;
        bool overflow = false;
    };
    [[nodiscard]] std::vector<Placed> place() const;
    [[nodiscard]] int frameWidth() const;
    void followFocus(::core::tui::Size viewport);

    ui::PageGeometry _geometry;
    int _pan = 0;
    int _viewport = 0;  ///< The width drawn, as of the last frame.
    ::core::tui::Component const* _followed = nullptr;
    ::core::tui::Rect _followedArea{};
};

/// The paths in text a terminal pasted for files dropped onto it: separated by whitespace, each possibly quoted with
/// `'` or `"`, or with a blank, a quote or a backslash escaped by `\`, or written as a `file://` URI whose `%XX`
/// escapes are decoded. A backslash before anything else, and every backslash of a token that starts with a drive
/// letter (`C:`) or `\\`, is part of the path.
[[nodiscard]] std::vector<std::string> parsePastedPaths(std::string_view text);

}  // namespace morph::tui::detail
