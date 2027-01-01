// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <core/tui/Component.hpp>
#include <core/tui/Screen.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace morph::tui::detail {

class ContainerBase;
class DragController;
class TableImpl;
class WidgetBase;

/// Which way keyboard focus moves.
enum class Direction : std::uint8_t { Forward, Backward };

/// What every widget of one backend shares: the screen, which widget owns which view, the roots, the open dialogs
/// and the spinner state.
struct Context {
    explicit Context(::core::tui::Screen& target);
    ~Context();
    Context(Context const&) = delete;
    Context& operator=(Context const&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    ::core::tui::Screen* screen;                                            ///< Where every view renders.
    std::unordered_map<::core::tui::Component const*, WidgetBase*> owners;  ///< Each registered view's widget.
    std::vector<WidgetBase*> roots;                                         ///< Widgets created with no parent.
    /// Open dialogs, in the order their frames (each one's `ContainerBase::host()`) are shown: the last one shown is
    /// drawn on top.
    std::vector<ContainerBase*> openDialogs;
    std::vector<WidgetBase*> busy;   ///< Busy widgets that are active.
    std::size_t activeBusy = 0;      ///< How many of `busy` the user could see: while any, the spinner animates.
    std::size_t animationFrame = 0;  ///< The spinner frame to draw.
    /// The widget whose press is waiting for its release, or null. Its view holds the screen's pointer capture while
    /// it is set: every press a widget sees, and the first frame or motion after the capture ended otherwise, end it
    /// (see `endPress`), so a press whose release never arrived clicks nothing later.
    WidgetBase* pressed = nullptr;
    /// Widgets that code is waiting on — code running a handler (see `focusWidget`), an open dialog that will hand
    /// the focus back — each through a pointer `forget` sets to null when that widget is destroyed.
    std::vector<WidgetBase**> watches;
    /// The field whose edit Esc gave up, until the user's next key or press, or until the field gets the focus again:
    /// it commits nothing when it is hidden or loses the focus meanwhile. What Esc changes reaches the widgets on a
    /// later turn, when the key has long been handled. Null otherwise.
    ::core::tui::Component const* givenUp = nullptr;
    /// While a dialog that is opening moves the focus inside, the widget the focus is leaving, or null: a dialog that
    /// the handler run by that leaving opens hands the focus back there too. Points into the opening call, where it
    /// is watched.
    WidgetBase** focusLeaving = nullptr;
    /// Widgets that have a popup open (a dropdown's list), which close it once the user cannot reach them (see
    /// `closeUnreachablePopups`).
    std::vector<WidgetBase*> popups;
    /// Tables holding row spans (or cells they lifted), whose spans `fit` plans before any size is asked: a lifted
    /// cell leaves its row's natural height, and the table is sized by its rows.
    std::vector<TableImpl*> spanTables;
    /// Numbers each widget as it is made, so of the widgets carrying one test id the first made is found.
    std::uint64_t nextSequence = 0;
    /// The live spotlights, which pick their target again whenever `targetsChanged` runs.
    std::vector<WidgetBase*> spotlights;
    /// The widget an open spotlight rings, drawn in reverse video; null for none.
    WidgetBase const* spotlit = nullptr;
    /// Tables over a `TableSource` whose last frame found the rows or the columns in view changed: `fit` reports
    /// them before any size is asked, so the mount realizes them outside a frame's drawing.
    std::vector<TableImpl*> windowTables;
    /// Tables over a `TableSource` that had the focus inside them when they were last looked at: `fit` looks again, as
    /// a table on a page that was hidden with the focus in it draws no frame that could find it gone.
    std::vector<TableImpl*> focusedTables;
    /// Widgets whose press `endPress` ended: `fit` finishes their gesture as the release would have.
    std::vector<WidgetBase*> endedPresses;
    /// The widget a press was over that did not take it, and the cell of the screen it was on, while the press goes
    /// outwards; null once a widget took it or it reached the last one.
    struct IgnoredPress {
        WidgetBase const* widget = nullptr;
        ::core::tui::Point point{};
    };
    IgnoredPress ignoredPress;
    /// Counts the changes that may alter a widget's natural size; a widget's kept measure is used only while this
    /// stands where it stood when the measure was taken. Starts past 0, which no kept measure holds.
    std::uint64_t sizeEpoch = 1;
    /// The clock every widget reads the time from (a table telling a double click from two clicks); a test may
    /// replace it.
    std::function<std::chrono::steady_clock::time_point()> now = [] { return std::chrono::steady_clock::now(); };
    /// The one drag gesture; last, so it is destroyed first and hides its overlays while the screen is still there.
    std::unique_ptr<DragController> drag;

    /// Gives up the edit of the focused field: Esc was pressed.
    void giveUpEdit() { givenUp = screen->focusedComponent(); }
    /// The user pressed a key or a button: a field that is still there is being edited as before.
    void userActs() noexcept { givenUp = nullptr; }

    /// Drops every kept measure: called by `WidgetBase::refresh`, and by whatever changes something a natural size
    /// reads without asking for a repaint.
    void sizesChanged() noexcept { ++sizeEpoch; }
    /// The widget owning @p view, or null for a component no widget registered (an overlay, the root).
    [[nodiscard]] WidgetBase* ownerOf(::core::tui::Component const* view) const;
    /// Drops every reference to a widget being destroyed.
    void forget(WidgetBase& widget);
    /// Ends the press waiting for its release, if any, and the drag it started. It clicks nothing, and a move the
    /// widget made by it (a slider's thumb, a splitter's handle) is finished where it stands before the next frame. A
    /// new press calls it, as does a press whose pointer capture ended without its release.
    void endPress();
    /// Tells the widgets of `endedPresses` that their gesture ended. Their handlers may destroy any widget.
    void reportEndedPresses();
    /// Tells every live spotlight that a test id, a widget's visibility or the set of widgets changed: each picks its
    /// target again. A widget made or destroyed, a test id set, a widget shown or hidden, and every frame call it.
    void targetsChanged() const;
    /// Whether an open spotlight's box stands where its target is no longer drawn: the frame just drawn moved or
    /// showed the target, so one more `fit` and draw puts the box beside it.
    [[nodiscard]] bool spotlightMisplaced() const;
};

/// Keeps the focused field from committing for as long as it lives: around a move to another container.
class GivenUpEdit {
public:
    explicit GivenUpEdit(Context& context)
        : _context{context}, _outer{std::exchange(context.givenUp, context.screen->focusedComponent())} {}
    ~GivenUpEdit() { _context.givenUp = _outer; }
    GivenUpEdit(GivenUpEdit const&) = delete;
    GivenUpEdit& operator=(GivenUpEdit const&) = delete;
    GivenUpEdit(GivenUpEdit&&) = delete;
    GivenUpEdit& operator=(GivenUpEdit&&) = delete;

private:
    Context& _context;
    ::core::tui::Component const* _outer;
};

}  // namespace morph::tui::detail
