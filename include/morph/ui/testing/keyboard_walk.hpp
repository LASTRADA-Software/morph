// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../reactive/signal.hpp"
#include "../backend.hpp"
#include "../mount.hpp"
#include "../view.hpp"
#include "backend_conformance.hpp"

/// @file
/// @brief The keyboard and scrolling walk-through every front end passes: whole screens walked with the keys and the
///        wheel a person has, never with a focus the test sets.
///
/// Specified in `docs/spec/ui/backend_contract.md`, "The keyboard and scrolling walk".

namespace morph::ui::testing {

/// @brief A `ConformanceProbe` of a front end that draws and takes keys, with the input a walk uses.
///
/// Unlike `ConformanceProbe::press`, no operation here moves the focus to a widget first: a key goes to whatever has
/// the focus, so a widget the keys cannot reach is never reached.
class WalkProbe : public ConformanceProbe {
public:
    /// @brief Presses a chord on whatever has the focus.
    /// @param chord The chord, as `KeyBinding::chord` writes it.
    virtual void pressKey(std::string_view chord) = 0;

    /// @brief Turns the mouse wheel with the pointer at the middle of what a widget shows, and waits until the
    ///        scrolling it starts has ended.
    /// @param over  The widget under the pointer.
    /// @param steps The notches: positive scrolls towards the end, negative towards the start.
    virtual void wheel(Widget& over, int steps) = 0;

    /// @brief The window or the screen, in the units of `boundsOf`.
    /// @return Its bounds.
    [[nodiscard]] virtual WidgetBounds surface() = 0;

    /// @brief Takes the focus to a column's header with the keys the front end documents for it, from wherever it is.
    /// @param table  The table.
    /// @param column The column's index among the table's columns.
    /// @return Whether the header has the focus then.
    [[nodiscard]] virtual bool walkToHeader(Widget& table, std::size_t column) = 0;

    /// @brief Where a column's header is drawn, in the units of `boundsOf`.
    /// @param table  The table.
    /// @param column The column's index among the table's columns.
    /// @return Its bounds; none while it is not drawn, as past the edge of a table that does not scroll sideways.
    [[nodiscard]] virtual std::optional<WidgetBounds> headerBoundsOf(Widget const& table, std::size_t column) = 0;
};

/// @brief One case of the walk.
struct WalkCase {
    /// @brief What the case checks; unique among the cases.
    std::string_view name;
    /// @brief Runs the case: `nullopt` when the front end passes, else what went wrong.
    std::function<std::optional<std::string>(WalkProbe&)> run;
};

namespace detail {

/// @brief Whether a widget is drawn, and drawn inside a box: along both axes, within half a unit.
/// @param outer The box.
/// @param inner The widget's bounds.
/// @return True when it is.
[[nodiscard]] inline bool inside(WidgetBounds const& outer, WidgetBounds const& inner) {
    constexpr double slack = 0.5;
    return inner.width > 0 && inner.height > 0 && inner.x >= outer.x - slack && inner.y >= outer.y - slack &&
           inner.x + inner.width <= outer.x + outer.width + slack &&
           inner.y + inner.height <= outer.y + outer.height + slack;
}

/// @brief Bounds as text, for a message.
/// @param bounds The bounds.
/// @return Such as `(1.0, 2.0) 3.0x4.0`.
[[nodiscard]] inline std::string boundsText(WidgetBounds const& bounds) {
    return "(" + std::to_string(bounds.x) + ", " + std::to_string(bounds.y) + ") " + std::to_string(bounds.width) +
           "x" + std::to_string(bounds.height);
}

/// @brief A button named `prefix` and a number.
/// @param prefix The start of its label.
/// @param number The number.
/// @return The node.
[[nodiscard]] inline Node numberedButton(std::string const& prefix, int number) {
    return ui::button({.label = prefix + std::to_string(number)});
}

/// @brief A column of numbered buttons.
/// @param prefix The start of their labels.
/// @param count  How many.
/// @return The node.
[[nodiscard]] inline Node buttonColumn(std::string const& prefix, int count) {
    std::vector<Node> buttons;
    buttons.reserve(static_cast<std::size_t>(count));
    for (int number = 1; number <= count; ++number) {
        buttons.push_back(numberedButton(prefix, number));
    }
    return ui::column(Column{.children = std::move(buttons)});
}

/// @brief A vertical scroll of a fixed height.
/// @param child  What it scrolls.
/// @param height Its height.
/// @return The node.
[[nodiscard]] inline Node scrollOf(Node child, int height) {
    Scroll scroll{.child = std::move(child), .axis = Axis::Vertical};
    scroll.common.layout = {.width = Sizing::stretch(), .height = Sizing::fixed(height)};
    return ui::scroll(std::move(scroll));
}

/// @brief Collects a container's children, or its only child's when that is a container itself.
/// @param probe  The front end under test.
/// @param parent The container; null has no children.
/// @return The children, in order; none is null.
[[nodiscard]] inline std::vector<Widget*> childrenOf(WalkProbe& probe, Widget const* parent) {
    std::vector<Widget*> children;
    ContainerWidget const* const container = parent == nullptr ? nullptr : asContainer(*parent);
    if (container == nullptr) {
        return children;
    }
    for (std::size_t index = 0; index < probe.childCount(*container); ++index) {
        if (auto* const child = probe.childAt(*container, index)) {
            children.push_back(child);
        }
    }
    return children;
}

/// @brief Whether a widget has the focus, or a table has it on one of its rows.
/// @param probe  The front end under test.
/// @param widget The widget.
/// @return Whether it has.
[[nodiscard]] inline bool holdsFocus(WalkProbe& probe, Widget const& widget) {
    return probe.hasFocus(widget) ||
           (dynamic_cast<TableWidget const*>(&widget) != nullptr &&
            std::ranges::any_of(childrenOf(probe, &widget), [&](Widget const* row) { return probe.hasFocus(*row); }));
}

/// @brief Which of some widgets has the focus, as `holdsFocus` tells.
/// @param probe   The front end under test.
/// @param widgets The widgets.
/// @return Its position; none when none has it.
[[nodiscard]] inline std::optional<std::size_t> focusedAmong(WalkProbe& probe, std::span<Widget* const> widgets) {
    auto const holder =
        std::ranges::find_if(widgets, [&](Widget const* widget) { return holdsFocus(probe, *widget); });
    if (holder == widgets.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(std::distance(widgets.begin(), holder));
}

/// @brief Walks from one widget to the next with a chord, checking that each press moves the focus to the next and
///        that the focused one is drawn inside every box given.
/// @param probe   The front end under test.
/// @param checks  The case's checks.
/// @param chord   `Tab` or `Shift+Tab`.
/// @param widgets The widgets, in the order the chord reaches them; the first has the focus already.
/// @param boxes   The areas each focused widget must lie in.
inline void walkThrough(WalkProbe& probe, Checks& checks, std::string_view chord, std::span<Widget* const> widgets,
                        std::span<Widget const* const> boxes) {
    std::size_t presses = 0;
    for (Widget const* const widget : widgets) {
        if (widget != widgets.front()) {
            probe.pressKey(chord);
        }
        std::string const what = "after " + std::to_string(presses) + " presses of " + std::string{chord};
        checks.that(probe.hasFocus(*widget), what + " the focus is not on '" + probe.textOf(*widget) + "'");
        WidgetBounds const drawn = probe.boundsOf(*widget).value_or(WidgetBounds{});
        checks.that(inside(probe.surface(), drawn),
                    what + " the focused widget lies outside the screen, at " + boundsText(drawn));
        for (Widget const* const box : boxes) {
            WidgetBounds const area = probe.boundsOf(*box).value_or(WidgetBounds{});
            checks.that(inside(area, drawn), what + " the focused widget at " + boundsText(drawn) +
                                                 " lies outside the area at " + boundsText(area));
        }
        ++presses;
    }
}

/// @brief Presses a chord until a widget has the focus.
/// @param probe  The front end under test.
/// @param chord  The chord.
/// @param target The widget.
/// @param most   The most presses to try.
/// @return Whether it has the focus.
[[nodiscard]] inline bool walkTo(WalkProbe& probe, std::string_view chord, Widget const& target, int most = 40) {
    for (int press = 0; press < most && !probe.hasFocus(target); ++press) {
        probe.pressKey(chord);
    }
    return probe.hasFocus(target);
}

/// @brief A widget and its place in a walk, reversed.
/// @param widgets The widgets.
/// @return Them, last first.
[[nodiscard]] inline std::vector<Widget*> reversed(std::vector<Widget*> widgets) {
    std::ranges::reverse(widgets);
    return widgets;
}

/// @brief Walk: one control of every kind that takes input, in a scroll shorter than them, with a disabled and a
///        hidden button among them. Tab reaches every control in the order they stand, never the disabled or the
///        hidden button, and Shift+Tab reaches them all in the opposite order; each focused control lies in the
///        scroll. A kind may have several stops of its own.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkReachesEveryControl(WalkProbe& probe) {
    using Options = std::vector<SelectOption>;
    Options const options{{.key = Key{std::int64_t{1}}, .label = "One"},
                          {.key = Key{std::int64_t{2}}, .label = "Two"}};
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<std::string_view> const names{"first", "text input", "text area", "check box",  "dropdown",
                                              "radio", "segmented",  "slider",    "date input", "file picker",
                                              "menu",  "table",      "disabled",  "hidden",     "last"};
    Mounted const view{
        probe.runtime(), probe.backend(),
        scrollOf(
            ui::column(
                {.children = {ui::button({.label = "first"}), ui::textInput({.value = "text"}),
                              ui::textInput({.value = "lines", .mode = TextInputMode::Multiline}),
                              ui::checkbox({.label = "check", .checked = false}), ui::select({.options = options}),
                              ui::select({.options = options, .style = SelectStyle::Radio}),
                              ui::select({.options = options, .style = SelectStyle::Segmented}),
                              ui::slider({.value = std::int64_t{5}, .maximum = 10}), ui::dateTimeInput({}),
                              ui::filePicker({.path = "/p"}),
                              ui::menu({.items = {{.label = "entry"}}, .style = MenuStyle::Button, .label = "Menu"}),
                              entryTable(rows, {.selectionMode = SelectionMode::Single}),
                              ui::button({.label = "disabled", .common = {.enabled = false}}),
                              ui::button({.label = "hidden", .common = {.visible = false}}),
                              ui::button({.label = "last"})}}),
            12)};
    probe.settle();
    std::vector<Widget*> const controls = childrenOf(probe, childOf(probe, &view.root(), 0));
    if (controls.size() != names.size()) {
        return "the column shows " + std::to_string(controls.size()) + " controls";
    }
    Checks checks;
    // The positions in the order the focus first came to each, from the control that has it.
    auto const walk = [&](std::string_view chord) {
        std::vector<std::size_t> met;
        constexpr int most = 80;
        for (int press = 0; press < most; ++press) {
            std::optional<std::size_t> const place = focusedAmong(probe, controls);
            if (place && !std::ranges::contains(met, *place)) {
                met.push_back(*place);
                WidgetBounds const area = probe.boundsOf(view.root()).value_or(WidgetBounds{});
                WidgetBounds const drawn = probe.boundsOf(*controls.at(*place)).value_or(WidgetBounds{});
                // One taller than the scroll shows its start or a part that has the focus, and a radio group or a
                // table the option or the row that has it.
                bool const shown =
                    drawn.height > area.height || names.at(*place) == "radio" || names.at(*place) == "table"
                        ? drawn.y < area.y + area.height && drawn.y + drawn.height > area.y
                        : inside(area, drawn);
                checks.that(shown, "the focused " + std::string{names.at(*place)} + " at " + boundsText(drawn) +
                                       " lies outside the scroll at " + boundsText(area));
            }
            if (place && met.size() > 1 && (*place == 0 || *place + 1 == controls.size())) {
                break;
            }
            probe.pressKey(chord);
        }
        std::string text;
        for (std::size_t const place : met) {
            text += (text.empty() ? "" : ", ") + std::string{names.at(place)};
        }
        return text;
    };
    checks.that(walkTo(probe, "Tab", *controls.front()), "Tab never reaches the first button");
    checks.text("the controls Tab reaches",
                "first, text input, text area, check box, dropdown, radio, segmented, slider, date input, file "
                "picker, menu, table, last",
                walk("Tab"));
    checks.text("the controls Shift+Tab reaches",
                "last, table, menu, file picker, date input, slider, segmented, radio, dropdown, check box, text "
                "area, text input, first",
                walk("Shift+Tab"));
    return checks.result();
}

/// @brief Walk: 30 buttons in a scroll that shows a few of them, between two buttons outside it. Each Tab moves one
///        button on and Shift+Tab one back, and the focused button lies in the scroll.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkScrollsToTheFocus(WalkProbe& probe) {
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::button({.label = "before"}), scrollOf(buttonColumn("button ", 30), 9),
                                 ui::button({.label = "after"})}})};
    probe.settle();
    std::vector<Widget*> const outer = childrenOf(probe, &view.root());
    if (outer.size() != 3) {
        return "the column does not show its three children";
    }
    std::vector<Widget*> const buttons = childrenOf(probe, childOf(probe, outer.at(1), 0));
    if (buttons.size() != 30) {
        return "the scroll does not show its 30 buttons";
    }
    Checks checks;
    std::array<Widget const*, 1> const box{outer.at(1)};
    checks.that(walkTo(probe, "Tab", *outer.at(0)), "Tab never reaches the button before the scroll");
    checks.that(walkTo(probe, "Tab", *buttons.front()), "Tab never enters the scroll");
    walkThrough(probe, checks, "Tab", buttons, box);
    probe.pressKey("Tab");
    checks.that(probe.hasFocus(*outer.at(2)), "Tab on the scroll's last button does not leave the scroll");
    probe.pressKey("Shift+Tab");
    walkThrough(probe, checks, "Shift+Tab", reversed(buttons), box);
    return checks.result();
}

/// @brief Walk: a scroll of 20 buttons inside a scroll, with 20 lines of text above it and a button far below. The
///        focused button lies in both scrolls, the outer one moving too.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkScrollsNestedScrolls(WalkProbe& probe) {
    auto const lines = [] {
        std::vector<Node> texts;
        for (int line = 1; line <= 20; ++line) {
            texts.push_back(ui::text({.text = "line " + std::to_string(line)}));
        }
        return ui::column(Column{.children = std::move(texts)});
    };
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {scrollOf(ui::column({.children = {lines(), scrollOf(buttonColumn("inner ", 20), 6),
                                                                   lines(), ui::button({.label = "far"})}}),
                                          12)}})};
    probe.settle();
    Widget const* const outer = childOf(probe, &view.root(), 0);
    std::vector<Widget*> const parts = childrenOf(probe, childOf(probe, outer, 0));
    std::vector<Widget*> const buttons =
        parts.size() == 4 ? childrenOf(probe, childOf(probe, parts.at(1), 0)) : std::vector<Widget*>{};
    if (buttons.size() != 20) {
        return "the inner scroll does not show its 20 buttons";
    }
    Checks checks;
    std::array<Widget const*, 2> const both{outer, parts.at(1)};
    checks.that(walkTo(probe, "Tab", *buttons.front()), "Tab never enters the inner scroll");
    walkThrough(probe, checks, "Tab", buttons, both);
    checks.that(walkTo(probe, "Tab", *parts.at(3), 3), "Tab never reaches the button below the inner scroll");
    std::array<Widget*, 1> const far{parts.at(3)};
    std::array<Widget const*, 1> const around{outer};
    walkThrough(probe, checks, "Tab", far, around);
    checks.that(walkTo(probe, "Shift+Tab", *buttons.back(), 3), "Shift+Tab never goes back into the inner scroll");
    walkThrough(probe, checks, "Shift+Tab", reversed(buttons), both);
    return checks.result();
}

/// @brief Walk of a dialog or a drawer whose content is taller than the screen: a button behind it opens it, the focus
///        goes inside, Tab brings each of its 40 buttons into view and then goes round inside it, Esc closes it, and
///        the button that opened it has the focus again.
/// @param probe The front end under test.
/// @param what  `dialog` or `drawer`, for the messages.
/// @param own   Whether the content stands in a scroll of its own; else the box itself must bring it into view.
/// @param make  Makes the box from whether it is open, its content and what its dismissal runs.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkTallBox(
    WalkProbe& probe, std::string const& what, bool own, std::function<Node(Prop<bool>, Node, Action)> const& make) {
    reactive::Signal<bool> open{probe.runtime(), false};
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::button({.label = "other"}),
                                 ui::button({.label = "open", .onClick = [&open] { open.set(true); }}),
                                 make([&open] { return open.get(); },
                                      own ? scrollOf(buttonColumn("inside ", 40), 12) : buttonColumn("inside ", 40),
                                      [&open] { open.set(false); })}})};
    probe.settle();
    std::vector<Widget*> const behind = childrenOf(probe, &view.root());
    if (behind.size() != 3) {
        return "the column does not show its three children";
    }
    Checks checks;
    checks.that(walkTo(probe, "Tab", *behind.at(1)), "Tab never reaches the button that opens the " + what);
    probe.pressKey("Enter");
    probe.settle();
    Widget const* const content = childOf(probe, behind.at(2), 0);
    std::vector<Widget*> const buttons = childrenOf(probe, own ? childOf(probe, content, 0) : content);
    if (!open.get() || buttons.size() != 40) {
        return "Enter does not open the " + what + " with its 40 buttons";
    }
    checks.that(!focusedAmong(probe, std::span{behind}.first(2)),
                "opening the " + what + " leaves the focus behind it");
    checks.that(walkTo(probe, "Tab", *buttons.front(), 5), "Tab never reaches the first button in the " + what);
    walkThrough(probe, checks, "Tab", buttons, {});
    // Past the last one the box's own controls may have stops; the walk then starts again inside.
    bool round = false;
    for (int press = 0; press < 5 && !round; ++press) {
        probe.pressKey("Tab");
        checks.that(!focusedAmong(probe, std::span{behind}.first(2)), "Tab leaves the open " + what);
        round = probe.hasFocus(*buttons.front());
    }
    checks.that(round, "Tab does not go round inside the " + what);
    std::array<Widget*, 1> const first{buttons.front()};
    walkThrough(probe, checks, "Tab", first, {});
    probe.pressKey("Escape");
    probe.settle();
    checks.that(!open.get(), "Esc does not dismiss the " + what);
    checks.that(probe.hasFocus(*behind.at(1)), "closing the " + what + " does not give the focus back to its opener");
    return checks.result();
}

/// @brief Makes a dialog for `walkTallBox`.
/// @param open    Whether it is open.
/// @param child   Its content.
/// @param dismiss What its dismissal runs.
/// @return The node.
[[nodiscard]] inline Node tallDialog(Prop<bool> open, Node child, Action dismiss) {
    return ui::dialog(
        {.open = std::move(open), .title = "Tall", .child = std::move(child), .onDismiss = std::move(dismiss)});
}

/// @brief Makes a drawer for `walkTallBox`.
/// @param open    Whether it is open.
/// @param child   Its content.
/// @param dismiss What its dismissal runs.
/// @return The node.
[[nodiscard]] inline Node tallDrawer(Prop<bool> open, Node child, Action dismiss) {
    return ui::drawer(
        {.open = std::move(open), .title = "Tall", .child = std::move(child), .onDismiss = std::move(dismiss)});
}

/// @brief Rows named `row 1` and on.
/// @param count How many.
/// @return They.
[[nodiscard]] inline std::vector<Entry> numberedRows(int count) {
    std::vector<Entry> rows;
    for (int row = 1; row <= count; ++row) {
        rows.push_back({.id = row, .label = "row " + std::to_string(row)});
    }
    return rows;
}

/// @brief Walk through a table of 30 rows with the arrows, Home, End and the page keys. Space selects the current
///        row, which tells which one it is; each time it lies in the area that scrolls.
/// @param probe The front end under test.
/// @param table The table's node over `numberedRows(30)`, a `Single` one.
/// @param own   Whether the table has a height of its own and scrolls its rows itself; else a scroll around it does.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkRows(WalkProbe& probe, Node table, bool own) {
    constexpr std::size_t count = 30;
    Node held = own ? std::move(table) : scrollOf(std::move(table), 10);
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::column({.children = {ui::button({.label = "before"}), std::move(held)}})};
    probe.settle();
    Widget* const area = childOf(probe, &view.root(), 1);
    Widget* const rows = own ? area : childOf(probe, area, 0);
    if (rows == nullptr || childOf(probe, rows, count - 1) == nullptr) {
        return "the table does not hold its 30 rows";
    }
    Checks checks;
    checks.that(walkTo(probe, "Tab", *childOf(probe, &view.root(), 0)), "Tab never reaches the button before");
    // Into the rows, past the stops the headers may have: a stop is the rows' once Space selects.
    for (int press = 0; press < 5 && probe.selectedRows(*rows).empty(); ++press) {
        probe.pressKey("Tab");
        probe.pressKey("Space");
        probe.settle();
    }
    checks.text("the row the table's focus starts at", "0", rowTexts(probe.selectedRows(*rows)));
    auto const expectAt = [&](std::string const& how, std::size_t row) {
        if (probe.selectedRows(*rows) != std::vector<std::size_t>{row}) {
            probe.pressKey("Space");
            probe.settle();
        }
        checks.text("the current row after " + how, std::to_string(row), rowTexts(probe.selectedRows(*rows)));
        WidgetBounds const drawn = probe.boundsOf(*childOf(probe, rows, row)).value_or(WidgetBounds{});
        WidgetBounds const seen = probe.boundsOf(*area).value_or(WidgetBounds{});
        checks.that(within(seen, drawn), "after " + how + " the current row at " + boundsText(drawn) +
                                             " lies outside the area at " + boundsText(seen));
    };
    for (std::size_t row = 1; row < count; ++row) {
        probe.pressKey("Down");
        expectAt(std::to_string(row) + " times Down", row);
    }
    for (std::size_t row = count - 1; row > 0; --row) {
        probe.pressKey("Up");
        expectAt("Up from row " + std::to_string(row), row - 1);
    }
    probe.pressKey("End");
    expectAt("End", count - 1);
    probe.pressKey("Home");
    expectAt("Home", 0);
    for (std::size_t press = 0; press < count; ++press) {
        probe.pressKey("PageDown");
    }
    expectAt("PageDown to the end", count - 1);
    for (std::size_t press = 0; press < count; ++press) {
        probe.pressKey("PageUp");
    }
    expectAt("PageUp to the start", 0);
    return checks.result();
}

/// @brief Walk: `walkRows` in a table as tall as its rows inside a scroll.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkRowsInScroll(WalkProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), numberedRows(30)};
    return walkRows(probe, entryTable(rows, {.selectionMode = SelectionMode::Single}), false);
}

/// @brief Walk: `walkRows` in a table of a fixed height.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkRowsOfFixedTable(WalkProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), numberedRows(30)};
    TableOptions options{.selectionMode = SelectionMode::Single};
    options.common.layout = {.width = Sizing::stretch(), .height = Sizing::fixed(10)};
    return walkRows(probe, entryTable(rows, std::move(options)), true);
}

/// @brief Walk: a table of 12 sortable columns, wider than the table's place. The keys reach the header of the first,
///        a middle and the last column, and Enter on it sorts by it; one that is drawn lies inside the table then.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkHeadersOfWideTable(WalkProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<TableColumn> columns;
    columns.reserve(12);
    for (int column = 0; column < 12; ++column) {
        columns.push_back({.label = "Column " + std::to_string(column), .width = Sizing::fixed(14), .sortable = true});
    }
    std::vector<std::size_t> sorted;
    TableOptions options{.selectionMode = SelectionMode::Single,
                         .onSort = [&sorted](std::size_t column, HeaderClick) { sorted.push_back(column); }};
    options.common.layout = {.width = Sizing::fixed(50), .height = Sizing::content()};
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column(
            {.children = {ui::row({.children = {columnsTable(rows, std::move(columns), std::move(options))}})}})};
    probe.settle();
    Widget* const table = childOf(probe, childOf(probe, &view.root(), 0), 0);
    if (table == nullptr) {
        return "a Table in a Row is not shown";
    }
    Checks checks;
    for (std::size_t const column : {std::size_t{0}, std::size_t{6}, std::size_t{11}}) {
        std::string const which = "column " + std::to_string(column) + "'s header";
        sorted.clear();
        if (!probe.walkToHeader(*table, column)) {
            return "the keys never reach " + which;
        }
        std::optional<WidgetBounds> const drawn = probe.headerBoundsOf(*table, column);
        WidgetBounds const area = probe.boundsOf(*table).value_or(WidgetBounds{});
        checks.that(drawn.has_value() || column != 0, which + " is not drawn");
        checks.that(!drawn || inside(area, *drawn), which + " at " + boundsText(drawn.value_or(WidgetBounds{})) +
                                                        " has the focus outside the table at " + boundsText(area));
        probe.pressKey("Enter");
        probe.settle();
        checks.that(sorted == std::vector<std::size_t>{column}, "Enter on " + which + " does not sort by it once");
    }
    return checks.result();
}

/// @brief Walk: each control is reached with Tab and operated with its keys alone: Enter and Space on a button, Space
///        on a check box, Right on a slider, on a segmented select and on the tabs, Down and Space in a radio group,
///        Enter on a collapsible's header, and typing in a text field.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkOperatesEveryControl(WalkProbe& probe) {
    std::vector<SelectOption> const options{{.key = Key{std::int64_t{1}}, .label = "One"},
                                            {.key = Key{std::int64_t{2}}, .label = "Two"}};
    std::optional<Key> const first{Key{std::int64_t{1}}};
    std::string did;
    auto const note = [&did](std::string_view what) {
        return [&did, what](auto const&...) { did += (did.empty() ? "" : " ") + std::string{what}; };
    };
    struct Driven {
        std::string_view name;
        Node node;
        std::vector<std::string_view> chords;
        std::string_view expected;
    };
    std::vector<Driven> driven;
    driven.push_back({.name = "button",
                      .node = ui::button({.label = "button", .onClick = note("click")}),
                      .chords = {"Enter", "Space"},
                      .expected = "click click"});
    driven.push_back({.name = "text input",
                      .node = ui::textInput({.value = "", .onChange = note("change")}),
                      .chords = {"x"},
                      .expected = "change"});
    driven.push_back({.name = "check box",
                      .node = ui::checkbox({.label = "check", .checked = false, .onToggle = note("toggle")}),
                      .chords = {"Space"},
                      .expected = "toggle"});
    driven.push_back({.name = "slider",
                      .node = ui::slider({.value = std::int64_t{5}, .maximum = 10, .onChange = note("slide")}),
                      .chords = {"Right"},
                      .expected = "slide"});
    driven.push_back(
        {.name = "segmented select",
         .node = ui::select(
             {.options = options, .selected = first, .onSelect = note("select"), .style = SelectStyle::Segmented}),
         .chords = {"Right"},
         .expected = "select"});
    driven.push_back(
        {.name = "radio group",
         .node = ui::select(
             {.options = options, .selected = first, .onSelect = note("select"), .style = SelectStyle::Radio}),
         .chords = {"Down", "Space"},
         .expected = "select"});
    driven.push_back({.name = "tabs",
                      .node = ui::tabs({.tabs = {{.label = "A", .node = ui::text({.text = "a"})},
                                                 {.label = "B", .node = ui::text({.text = "b"})}},
                                        .onSelect = note("tab")}),
                      .chords = {"Right"},
                      .expected = "tab"});
    driven.push_back({.name = "collapsible",
                      .node = ui::collapsible(
                          {.title = "section", .onToggle = note("fold"), .child = ui::text({.text = "content"})}),
                      .chords = {"Enter"},
                      .expected = "fold"});
    Checks checks;
    for (Driven& each : driven) {
        did.clear();
        Mounted const view{probe.runtime(), probe.backend(),
                           ui::column({.children = {ui::button({.label = "before"}), std::move(each.node),
                                                    ui::button({.label = "after"})}})};
        probe.settle();
        std::vector<Widget*> const children = childrenOf(probe, &view.root());
        if (children.size() != 3) {
            return "the column does not show its three children";
        }
        checks.that(walkTo(probe, "Tab", *children.at(0)), "Tab never reaches the button before");
        probe.pressKey("Tab");
        checks.that(!probe.hasFocus(*children.at(2)), "Tab passes over the " + std::string{each.name});
        for (std::string_view const chord : each.chords) {
            probe.pressKey(chord);
            probe.settle();
        }
        checks.text("what the keys did on the " + std::string{each.name}, each.expected, did);
    }
    return checks.result();
}

/// @brief Walk: a splitter's handle between two buttons is a stop of its own, whose arrow reports new sizes, and Tab
///        walks on from it.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkMovesSplitter(WalkProbe& probe) {
    int resized = 0;
    Splitter splitter{.children = {ui::button({.label = "left"}), ui::button({.label = "right"})},
                      .onResize = [&resized](std::vector<int> const&) { ++resized; }};
    splitter.common.layout = {.width = Sizing::fixed(60), .height = Sizing::fixed(5)};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::column({.children = {ui::splitter(std::move(splitter)), ui::button({.label = "after"})}})};
    probe.settle();
    std::vector<Widget*> const panes = childrenOf(probe, childOf(probe, &view.root(), 0));
    Widget const* const after = childOf(probe, &view.root(), 1);
    if (panes.size() != 2 || after == nullptr) {
        return "the splitter does not show its two panes";
    }
    Checks checks;
    checks.that(walkTo(probe, "Tab", *panes.at(0)), "Tab never reaches the first pane");
    // The handle is no widget of its own: it is the stop, before the button after the splitter, where neither pane's
    // button has the focus.
    for (int press = 0; press < 5 && focusedAmong(probe, panes); ++press) {
        probe.pressKey("Tab");
    }
    checks.that(!probe.hasFocus(*after), "Tab passes over the splitter's handle");
    probe.pressKey("Right");
    probe.settle();
    checks.that(resized > 0, "Right on the splitter's handle reports no sizes");
    checks.that(walkTo(probe, "Tab", *after, 3), "Tab does not walk on from the splitter's handle");
    return checks.result();
}

/// @brief How many of some lines, one under the other, lie in an area or above it: grows as the area scrolls down.
/// @param probe The front end under test.
/// @param area  The area that scrolls.
/// @param lines The lines, in order.
/// @return The number of the last line in view, from 1; 0 with none in view.
[[nodiscard]] inline std::size_t lastInView(WalkProbe& probe, Widget const& area, std::span<Widget* const> lines) {
    WidgetBounds const seen = probe.boundsOf(area).value_or(WidgetBounds{});
    std::size_t last = 0;
    std::size_t number = 0;
    for (Widget const* const line : lines) {
        ++number;
        if (inside(seen, probe.boundsOf(*line).value_or(WidgetBounds{}))) {
            last = number;
        }
    }
    return last;
}

/// @brief Turns the wheel one notch at a time until a widget lies in an area.
/// @param probe  The front end under test.
/// @param over   The widget under the pointer.
/// @param step   1 towards the end, -1 towards the start.
/// @param target The widget to bring into view.
/// @return Whether it lies in `over` then, after 60 notches at most.
[[nodiscard]] inline bool wheelTo(WalkProbe& probe, Widget& over, int step, Widget const& target) {
    auto const shown = [&] {
        return inside(probe.boundsOf(over).value_or(WidgetBounds{}), probe.boundsOf(target).value_or(WidgetBounds{}));
    };
    constexpr int most = 60;
    for (int notch = 0; notch < most && !shown(); ++notch) {
        probe.wheel(over, step);
    }
    return shown();
}

/// @brief Walk: the wheel over a scroll of 40 lines brings its last line in and, turned back, its first, and stops at
///        either end; the focus stays on the button outside.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> wheelScrollsToBothEnds(WalkProbe& probe) {
    std::vector<Node> texts;
    for (int line = 1; line <= 40; ++line) {
        texts.push_back(ui::text({.text = "line " + std::to_string(line)}));
    }
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::column({.children = {ui::button({.label = "before"}),
                                                scrollOf(ui::column(Column{.children = std::move(texts)}), 10)}})};
    probe.settle();
    Widget const* const button = childOf(probe, &view.root(), 0);
    Widget* const scroll = childOf(probe, &view.root(), 1);
    std::vector<Widget*> const lines = childrenOf(probe, childOf(probe, scroll, 0));
    if (button == nullptr || lines.size() != 40) {
        return "the scroll does not show its 40 lines";
    }
    Checks checks;
    checks.that(walkTo(probe, "Tab", *button), "Tab never reaches the button before the scroll");
    auto const seen = [&](Widget const& line) {
        return within(probe.boundsOf(*scroll).value_or(WidgetBounds{}), probe.boundsOf(line).value_or(WidgetBounds{}));
    };
    checks.that(seen(*lines.front()) && !seen(*lines.back()), "the scroll does not start at its first line");
    checks.that(wheelTo(probe, *scroll, 1, *lines.back()), "the wheel does not bring the last line into view");
    probe.wheel(*scroll, 3);
    checks.that(seen(*lines.back()) && !seen(*lines.front()), "the wheel moves the scroll past its end");
    checks.that(wheelTo(probe, *scroll, -1, *lines.front()), "the wheel does not bring the first line back into view");
    probe.wheel(*scroll, -3);
    checks.that(seen(*lines.front()), "the wheel moves the scroll past its start");
    checks.that(probe.hasFocus(*button), "the wheel moves the focus");
    return checks.result();
}

/// @brief Walk: the wheel over a scroll inside a scroll moves the inner one alone while that is far from its end, and
///        the outer one once it is there. The notch that brings the inner one to its end may move both.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> wheelPassesOutward(WalkProbe& probe) {
    std::vector<Node> below;
    for (int line = 1; line <= 40; ++line) {
        below.push_back(ui::text({.text = "below " + std::to_string(line)}));
    }
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {scrollOf(ui::column({.children = {scrollOf(buttonColumn("inner ", 12), 6),
                                                                   ui::column(Column{.children = std::move(below)})}}),
                                          12)}})};
    probe.settle();
    Widget const* const outer = childOf(probe, &view.root(), 0);
    Widget* const inner = childOf(probe, childOf(probe, outer, 0), 0);
    std::vector<Widget*> const buttons = childrenOf(probe, childOf(probe, inner, 0));
    if (buttons.size() != 12) {
        return "the inner scroll does not show its 12 buttons";
    }
    std::vector<Widget*> const lines = childrenOf(probe, childOf(probe, childOf(probe, outer, 0), 1));
    Checks checks;
    std::size_t const before = lastInView(probe, *outer, lines);
    checks.that(before > 0, "no line under the inner scroll is in view");
    probe.wheel(*inner, 1);
    checks.that(!inside(probe.boundsOf(*inner).value_or(WidgetBounds{}),
                        probe.boundsOf(*buttons.front()).value_or(WidgetBounds{})),
                "the wheel does not move the inner scroll");
    checks.that(lastInView(probe, *outer, lines) == before, "the wheel moves the outer scroll before the inner one");
    checks.that(wheelTo(probe, *inner, 1, *buttons.back()),
                "the wheel does not bring the inner scroll's last button into view");
    probe.wheel(*inner, 3);
    checks.that(lastInView(probe, *outer, lines) > before,
                "the wheel at the inner scroll's end does not move the outer one");
    return checks.result();
}

/// @brief Walk: the wheel over a slider, a dropdown, a segmented select and a number field inside a scroll changes
///        none of them.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> wheelChangesNoValue(WalkProbe& probe) {
    std::vector<SelectOption> const options{{.key = Key{std::int64_t{1}}, .label = "One"},
                                            {.key = Key{std::int64_t{2}}, .label = "Two"},
                                            {.key = Key{std::int64_t{3}}, .label = "Three"}};
    std::optional<Key> const second{Key{std::int64_t{2}}};
    std::string changed;
    auto const note = [&changed](std::string_view what) {
        return [&changed, what](auto const&...) { changed += std::string{what} + " "; };
    };
    std::vector<Node> children{
        ui::slider({.value = std::int64_t{5}, .maximum = 10, .onChange = note("slider")}),
        ui::select({.options = options, .selected = second, .onSelect = note("dropdown")}),
        ui::select(
            {.options = options, .selected = second, .onSelect = note("segmented"), .style = SelectStyle::Segmented}),
        ui::textInput({.value = "5", .onChange = note("number"), .decimals = 0})};
    std::size_t const fields = children.size();
    for (int line = 1; line <= 40; ++line) {
        children.push_back(ui::text({.text = "line " + std::to_string(line)}));
    }
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::column({.children = {scrollOf(ui::column(Column{.children = std::move(children)}), 16)}})};
    probe.settle();
    Widget* const scroll = childOf(probe, &view.root(), 0);
    std::vector<Widget*> const shown = childrenOf(probe, childOf(probe, scroll, 0));
    if (shown.size() <= fields) {
        return "the scroll does not show its fields";
    }
    std::span<Widget* const> const lines = std::span{shown}.subspan(fields);
    Checks checks;
    for (std::size_t field = 0; field < fields; ++field) {
        std::size_t const before = lastInView(probe, *scroll, lines);
        changed.clear();
        probe.wheel(*shown.at(field), 1);
        std::string const over = "the wheel over field " + std::to_string(field);
        checks.text("the values changed by " + over, "", changed);
        checks.that(lastInView(probe, *scroll, lines) > before, over + " does not scroll the area around it");
        checks.that(wheelTo(probe, *scroll, -1, *shown.front()), "the wheel does not go back to the first field");
    }
    return checks.result();
}

/// @brief Walk: an area with nothing in it to focus is a stop while it has something to scroll: Tab reaches it, End
///        and Home show its last and first line, and the page keys move it.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> keysScrollPlainText(WalkProbe& probe) {
    std::vector<Node> texts;
    for (int line = 1; line <= 40; ++line) {
        texts.push_back(ui::text({.text = "line " + std::to_string(line)}));
    }
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::column({.children = {ui::button({.label = "before"}),
                                                scrollOf(ui::column(Column{.children = std::move(texts)}), 10),
                                                ui::button({.label = "after"})}})};
    probe.settle();
    std::vector<Widget*> const children = childrenOf(probe, &view.root());
    std::vector<Widget*> const lines =
        children.size() == 3 ? childrenOf(probe, childOf(probe, children.at(1), 0)) : std::vector<Widget*>{};
    if (lines.size() != 40) {
        return "the scroll does not show its 40 lines";
    }
    Checks checks;
    auto const seen = [&](std::size_t line) {
        return within(probe.boundsOf(*children.at(1)).value_or(WidgetBounds{}),
                      probe.boundsOf(*lines.at(line)).value_or(WidgetBounds{}));
    };
    checks.that(walkTo(probe, "Tab", *children.at(0)), "Tab never reaches the button before the scroll");
    probe.pressKey("Tab");
    checks.that(!probe.hasFocus(*children.at(2)), "Tab passes over a scroll that has text to show");
    probe.pressKey("PageDown");
    probe.settle();
    checks.that(!seen(0), "PageDown does not move the text");
    probe.pressKey("End");
    probe.settle();
    checks.that(seen(39), "End does not show the last line");
    probe.pressKey("PageUp");
    probe.settle();
    checks.that(!seen(39), "PageUp does not move the text back");
    probe.pressKey("Home");
    probe.settle();
    checks.that(seen(0), "Home does not show the first line");
    probe.pressKey("Tab");
    checks.that(probe.hasFocus(*children.at(2)), "Tab does not walk on from the scroll");
    return checks.result();
}

/// @brief Walk: the focused button is hidden, and then the next one disabled. Enter clicks neither, and Tab still
///        reaches the last button.
/// @param probe The front end under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> walkGoesOnWhenItsHolderGoes(WalkProbe& probe) {
    reactive::Signal<bool> shown{probe.runtime(), true};
    reactive::Signal<bool> enabled{probe.runtime(), true};
    std::string clicked;
    auto const note = [&clicked](std::string_view what) { return [&clicked, what] { clicked += what; }; };
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::button({.label = "first"}),
                                 ui::button({.label = "hides",
                                             .onClick = note("hidden "),
                                             .common = {.visible = [&shown] { return shown.get(); }}}),
                                 ui::button({.label = "stops",
                                             .onClick = note("disabled "),
                                             .common = {.enabled = [&enabled] { return enabled.get(); }}}),
                                 ui::button({.label = "last"})}})};
    probe.settle();
    std::vector<Widget*> const buttons = childrenOf(probe, &view.root());
    if (buttons.size() != 4) {
        return "the column does not show its four buttons";
    }
    Checks checks;
    checks.that(walkTo(probe, "Tab", *buttons.at(1)), "Tab never reaches the second button");
    probe.pressKey("Enter");
    probe.settle();
    checks.text("the button Enter clicks while it is shown", "hidden ", clicked);
    clicked.clear();
    shown.set(false);
    probe.settle();
    // Enter on whatever has the focus now: the front end may leave it on the hidden button or move it on.
    if (!probe.hasFocus(*buttons.at(2))) {
        probe.pressKey("Enter");
        probe.settle();
    }
    checks.text("the buttons Enter clicks after the focused one was hidden", "", clicked);
    checks.that(walkTo(probe, "Tab", *buttons.at(2), 4), "Tab does not go on after the focused button was hidden");
    enabled.set(false);
    probe.settle();
    probe.pressKey("Enter");
    probe.settle();
    checks.text("the buttons Enter clicks after the focused one was disabled", "", clicked);
    checks.that(walkTo(probe, "Tab", *buttons.at(3), 4), "Tab does not go on after the focused button was disabled");
    return checks.result();
}

}  // namespace detail

/// @brief The walk's cases. A front end runs each on a fresh probe over its real window or screen.
/// @return The cases.
[[nodiscard]] inline std::span<WalkCase const> walkCases() {
    static std::array<WalkCase, 17> const cases{{
        {.name = "Tab reaches every control in order and Shift+Tab walks back",
         .run = detail::walkReachesEveryControl},
        {.name = "each control is operated with its keys alone", .run = detail::walkOperatesEveryControl},
        {.name = "a scroll follows the focus through 30 buttons and back", .run = detail::walkScrollsToTheFocus},
        {.name = "both of two nested scrolls follow the focus", .run = detail::walkScrollsNestedScrolls},
        {.name = "a dialog around a long scroll is walked, goes round and gives the focus back",
         .run = [](WalkProbe& probe) { return detail::walkTallBox(probe, "dialog", true, detail::tallDialog); }},
        {.name = "a drawer around a long scroll is walked, goes round and gives the focus back",
         .run = [](WalkProbe& probe) { return detail::walkTallBox(probe, "drawer", true, detail::tallDrawer); }},
        {.name = "a dialog taller than the screen brings its focused control into view",
         .run = [](WalkProbe& probe) { return detail::walkTallBox(probe, "dialog", false, detail::tallDialog); }},
        {.name = "a drawer taller than the screen brings its focused control into view",
         .run = [](WalkProbe& probe) { return detail::walkTallBox(probe, "drawer", false, detail::tallDrawer); }},
        {.name = "a table's current row stays in view in the scroll around it", .run = detail::walkRowsInScroll},
        {.name = "a table of fixed height keeps its current row in view", .run = detail::walkRowsOfFixedTable},
        {.name = "the keys reach and sort by every header of a table wider than its place",
         .run = detail::walkHeadersOfWideTable},
        {.name = "a splitter's handle is a stop whose arrow moves it", .run = detail::walkMovesSplitter},
        {.name = "an area of plain text is a stop that the keys scroll", .run = detail::keysScrollPlainText},
        {.name = "Tab goes on when the focused control is hidden or disabled",
         .run = detail::walkGoesOnWhenItsHolderGoes},
        {.name = "the wheel scrolls to both ends and leaves the focus", .run = detail::wheelScrollsToBothEnds},
        {.name = "the wheel at an inner scroll's end moves the outer one", .run = detail::wheelPassesOutward},
        {.name = "the wheel over a field scrolls and changes no value", .run = detail::wheelChangesNoValue},
    }};
    return cases;
}

/// @brief A case of the walk that a front end is known to fail.
struct WalkGap {
    /// @brief The case's `WalkCase::name`.
    std::string_view name;
    /// @brief A part of the message the case fails with, so that it fails for this reason and no other.
    std::string_view failure;
    /// @brief What the front end cannot do, for a reader of the test.
    std::string_view reason;
};

/// @brief Runs every case of the walk and collects what is not as declared: a case that fails without a gap, a gap
///        whose case passes or fails with another message, and a gap that names no case.
/// @param makeProbe Makes a fresh probe over a real window or screen.
/// @param gaps      The cases the front end is known to fail.
/// @return One message each; empty when all is as declared.
[[nodiscard]] inline std::vector<std::string> walkProblems(
    std::function<std::unique_ptr<WalkProbe>()> const& makeProbe, std::span<WalkGap const> gaps) {
    std::vector<std::string> problems;
    for (WalkGap const& gap : gaps) {
        if (std::ranges::find(walkCases(), gap.name, &WalkCase::name) == walkCases().end()) {
            problems.push_back("no case is named '" + std::string{gap.name} + "'");
        }
    }
    for (WalkCase const& each : walkCases()) {
        std::unique_ptr<WalkProbe> const probe = makeProbe();
        std::optional<std::string> const failure = each.run(*probe);
        auto const gap = std::ranges::find(gaps, each.name, &WalkGap::name);
        std::string const name{each.name};
        if (gap == gaps.end()) {
            if (failure) {
                problems.push_back(name + ": " + *failure);
            }
        } else if (!failure) {
            problems.push_back(name + ": passes, so its gap is no longer one");
        } else if (!failure->contains(gap->failure)) {
            problems.push_back(name + ": fails otherwise than its gap says: " + *failure);
        }
    }
    return problems;
}

}  // namespace morph::ui::testing
