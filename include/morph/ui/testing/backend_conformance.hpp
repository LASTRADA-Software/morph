// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "../../reactive/runtime.hpp"
#include "../../reactive/signal.hpp"
#include "../../util/datetime.hpp"
#include "../backend.hpp"
#include "../mount.hpp"
#include "../table_rows.hpp"
#include "../view.hpp"

/// @file
/// @brief The scripted cases every `IViewBackend` must pass, and the probe a backend author implements to run them.
///
/// Specified in `docs/spec/ui/backend_contract.md`, "The conformance suite".

namespace morph::ui::testing {

/// @brief Where a widget is drawn, in its backend's own units (a cell on the terminal; `Theme.unitWidth` and
///        `Theme.unitHeight` on Qt Quick), from the top left of the window or screen.
struct WidgetBounds {
    /// @brief The left edge.
    double x = 0;
    /// @brief The top edge.
    double y = 0;
    /// @brief The width.
    double width = 0;
    /// @brief The height.
    double height = 0;
};

/// @brief How the conformance cases read and drive one backend under test.
///
/// The driving operations act as a user would, through the backend's own input path where it has one; each may run
/// pending work before and after it. Reading operations report what the widget shows now.
///
/// Whether a handler can run after its widget was destroyed is observable only for a backend whose input can be
/// delivered later than the driving call, such as a queued connection; a probe whose `click` delivers before it
/// returns passes that case without exercising it.
class ConformanceProbe {
public:
    ConformanceProbe() = default;
    virtual ~ConformanceProbe() = default;
    ConformanceProbe(ConformanceProbe const&) = delete;
    ConformanceProbe& operator=(ConformanceProbe const&) = delete;
    ConformanceProbe(ConformanceProbe&&) = delete;
    ConformanceProbe& operator=(ConformanceProbe&&) = delete;

    /// @brief The backend under test.
    /// @return The backend every case mounts on.
    virtual IViewBackend& backend() = 0;

    /// @brief The runtime the cases' signals and mounts belong to.
    /// @return The runtime, whose owner `settle` drives.
    virtual reactive::Runtime& runtime() = 0;

    /// @brief Runs posted flushes and pending native events until nothing is left.
    virtual void settle() = 0;

    /// @brief The text a widget shows: a Text's or TextInput's text, a Button's or Checkbox's label, the label of the
    ///        option a Select marks, and a Slider's value text.
    /// @param widget The widget.
    /// @return The text, UTF-8; empty for a Select that marks no option.
    [[nodiscard]] virtual std::string textOf(Widget const& widget) = 0;

    /// @brief The widget's own visibility flag, as its last `setVisible` left it.
    ///
    /// Only the widget's own flag counts: a hidden ancestor, a collapsed panel or a closed dialog around it does
    /// not make this false. That is what `RecordingBackend` records, and it lets a case tell which Tabs page slot
    /// the mount hid.
    /// @param widget The widget.
    /// @return True for a new widget; false once `setVisible(false)` reached it and until `setVisible(true)` does.
    [[nodiscard]] virtual bool visibleOf(Widget const& widget) = 0;

    /// @brief Whether a widget accepts input, by its own flag: a disabled ancestor does not make this false, which
    ///        is what `RecordingBackend` records.
    /// @param widget The widget.
    /// @return True for a new widget; false once `setEnabled(false)` reached it and until `setEnabled(true)` does.
    [[nodiscard]] virtual bool enabledOf(Widget const& widget) = 0;

    /// @brief How many children a container has.
    /// @param container The container.
    /// @return The count.
    [[nodiscard]] virtual std::size_t childCount(ContainerWidget const& container) = 0;

    /// @brief A container's child.
    /// @param container The container.
    /// @param index The position.
    /// @return The child, or null past the end. A case drives it as it drives a root.
    [[nodiscard]] virtual Widget* childAt(ContainerWidget const& container, std::size_t index) = 0;

    /// @brief Activates a button as a user would.
    /// @param widget The button.
    virtual void click(Widget& widget) = 0;

    /// @brief Clicks at the horizontal middle of one widget and the vertical middle of another, as a user pointing
    ///        at a place that no single widget marks would: the column of @p across, the line of @p along. The
    ///        default is `click` on @p across, for a backend that reads no geometry.
    /// @param across The widget whose horizontal middle is clicked.
    /// @param along The widget whose vertical middle is clicked.
    virtual void clickAt(Widget& across, Widget& along) {
        static_cast<void>(along);
        click(across);
    }

    /// @brief Replaces a text field's text as a user typing would: whatever the field held is cleared first (select
    ///        all, or delete), so it ends up holding exactly @p text. `onChange` may see intermediate texts.
    /// @param widget The field.
    /// @param text The text to end up with.
    virtual void type(Widget& widget, std::string_view text) = 0;

    /// @brief Drags one widget onto another as a user would, releasing it at the position along the target's list
    ///        axis that @p position names: the leading edge for `Before`, the middle for `Into`, the trailing edge for
    ///        `After`.
    /// @param source The dragged widget.
    /// @param target The widget it is dropped on.
    /// @param position Where on the target the pointer is released.
    virtual void dragTo(Widget& source, Widget& target, DropPosition position) = 0;

    /// @brief Drags one widget onto the middle of another as a user would.
    /// @param source The dragged widget.
    /// @param target The widget it is dropped on.
    void drag(Widget& source, Widget& target) { dragTo(source, target, DropPosition::Into); }

    /// @brief Dismisses a dialog or drawer as a user would (Esc on the TUI), or a dismissible banner, or removes a
    ///        removable badge with its remove control.
    /// @param dialog The dialog, drawer, banner or badge.
    virtual void dismiss(Widget& dialog) = 0;

    /// @brief Selects rows of a table as a user would, so that the user's selection is exactly these rows.
    /// @param table The table.
    /// @param rows Positions among the table's current rows, in the order the user picks them: at least one, and
    ///        one only for a `Single` table.
    virtual void selectRows(Widget& table, std::vector<std::size_t> const& rows) = 0;

    /// @brief Clicks a row of a table as a user would, with the modifiers @p click stands for: none, Ctrl, or Shift.
    /// @param table The table.
    /// @param row   A position among the table's current rows.
    /// @param click How the click is modified.
    virtual void clickRow(Widget& table, std::size_t row, RowClick click) = 0;

    /// @brief Clicks a column's header of a table as a user would, with `Shift` held for `HeaderClick::Shift`.
    /// @param table  The table.
    /// @param column The column's index among the table's columns.
    /// @param click  Whether `Shift` is held.
    // NOLINTNEXTLINE(google-default-arguments): every probe takes the same default, and the cases rely on it.
    virtual void clickHeader(Widget& table, std::size_t column, HeaderClick click = HeaderClick::Plain) = 0;

    /// @brief The rows a table shows as selected.
    /// @param table The table.
    /// @return Their positions among the table's current rows, ascending.
    [[nodiscard]] virtual std::vector<std::size_t> selectedRows(Widget const& table) = 0;

    /// @brief Moves a text field's cursor as a user would (the arrow keys, a click), without changing the text.
    /// @param field The text field.
    /// @param position A byte offset into the text it shows.
    virtual void moveCursor(Widget& field, std::size_t position) = 0;

    /// @brief Where a text field's cursor is.
    /// @param field The text field.
    /// @return A byte offset into the text it shows.
    [[nodiscard]] virtual std::size_t cursorOf(Widget const& field) = 0;

    /// @brief Presses a keyboard chord as a user would with focus on a widget.
    /// @param focused The widget focus is on; the probe moves focus there first if it must.
    /// @param chord The chord, as a document declares it, such as `"Ctrl+S"`.
    virtual void press(Widget& focused, std::string_view chord) = 0;

    /// @brief Whether a widget has keyboard focus.
    /// @param widget The widget.
    /// @return True when it is the widget that has focus.
    [[nodiscard]] virtual bool hasFocus(Widget const& widget) = 0;

    /// @brief Chooses a menu entry as a user would, opening each submenu on the path first.
    /// @param menu The menu.
    /// @param path The entry's index at each level, from the top.
    virtual void chooseMenuEntry(Widget& menu, std::vector<std::size_t> const& path) = 0;

    /// @brief Opens a dropdown select's list, as a user would. The default is `click`.
    /// @param select The select.
    virtual void openSelect(Widget& select) { click(select); }

    /// @brief Makes the search line of a select's open list hold @p text, as a user typing would. The default does
    ///        nothing, and the cases that search fail on it.
    /// @param select The select, its list open.
    /// @param text The text to end up with.
    virtual void searchSelect(Widget& select, std::string_view text) {
        static_cast<void>(select);
        static_cast<void>(text);
    }

    /// @brief Chooses a row of a select's open list, as a user would. The default does nothing.
    /// @param select The select, its list open.
    /// @param row The row's index in `listedRows`.
    virtual void chooseListed(Widget& select, std::size_t row) {
        static_cast<void>(select);
        static_cast<void>(row);
    }

    /// @brief The rows of a select's list, each as `SelectList::spoken` says it, a heading after `# `, and an option
    ///        that is chosen followed by its place among the chosen ones in brackets. The default reads none.
    /// @param select The select.
    /// @return The rows, from the top.
    [[nodiscard]] virtual std::vector<std::string> listedRows(Widget const& select) {
        static_cast<void>(select);
        return {};
    }

    /// @brief Opens or closes a collapsible section with its own control, as a user would.
    /// @param section The section.
    /// @param open The state asked for.
    virtual void expand(Widget& section, bool open) = 0;

    /// @brief Drops files from the operating system onto a drop zone, as a user would.
    /// @param zone The drop zone.
    /// @param paths The files' paths, in the order dropped; not empty.
    virtual void dropFiles(Widget& zone, std::vector<std::string> const& paths) = 0;

    /// @brief What assistive technology reads as a widget's description: a slider's value text, a field's messages and
    ///        then its description, joined by line feeds; an overlay's description. A probe that reads none keeps the
    ///        default, and the cases that read one fail on it.
    /// @param widget The widget.
    /// @return The description; `nullopt` when the probe reads none.
    [[nodiscard]] virtual std::optional<std::string> descriptionOf(Widget const& widget) {
        static_cast<void>(widget);
        return std::nullopt;
    }

    /// @brief Where a widget is drawn, for the layout cases (`layoutConformanceCases`). A backend that lays nothing
    ///        out, such as `RecordingBackend`, answers none and runs only `conformanceCases`; a layout case run on
    ///        it fails.
    /// @param widget The widget.
    /// @return Its bounds, in the backend's own units; `nullopt` when the probe reads no geometry.
    [[nodiscard]] virtual std::optional<WidgetBounds> boundsOf(Widget const& widget) {
        static_cast<void>(widget);
        return std::nullopt;
    }

    /// @brief Where a text's lines are drawn: the box around them, in the units `boundsOf` uses, from the top left of
    ///        the window or screen. For the layout cases that place a text within its own width.
    /// @param widget The text.
    /// @return The box; `nullopt` when the probe reads none.
    [[nodiscard]] virtual std::optional<WidgetBounds> textExtentOf(Widget const& widget) {
        static_cast<void>(widget);
        return std::nullopt;
    }

    /// @brief The widget a spotlight rings now, for the spotlight cases (`spotlightConformanceCases`).
    /// @param spotlight The spotlight.
    /// @return The widget, or null when it rings none or the probe reads none.
    [[nodiscard]] virtual Widget const* targetOf(SpotlightWidget const& spotlight) {
        static_cast<void>(spotlight);
        return nullptr;
    }

    /// @brief Opens a header's menu, or the table's menu, as a user would (a right click on the header, or the `⋯`
    ///        button), reads its entries, and closes it.
    /// @param table  The table.
    /// @param column The column, or none for the table's menu.
    /// @return The entries of the top level; none when the probe reads none.
    [[nodiscard]] virtual std::vector<MenuEntry> headerMenu(Widget& table, std::optional<std::size_t> column) {
        static_cast<void>(table);
        static_cast<void>(column);
        return {};
    }

    /// @brief Opens a header's menu, or the table's menu, and chooses an entry as a user would, opening each submenu
    ///        on the path first.
    /// @param table  The table.
    /// @param column The column, or none for the table's menu.
    /// @param path   The entry's index at each level, from the top.
    virtual void chooseHeaderMenuEntry(Widget& table, std::optional<std::size_t> column,
                                       std::vector<std::size_t> const& path) {
        static_cast<void>(table);
        static_cast<void>(column);
        static_cast<void>(path);
    }

    /// @brief Moves a column as a user would: dragging its header, or the keys on a focused header.
    /// @param table    The table.
    /// @param column   The column's index among the table's columns.
    /// @param position Its new place among the visible columns.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): (`column`, `position`): the column to move then where it goes, as the backend's `moveColumn` reads
    virtual void moveColumn(Widget& table, std::size_t column, std::size_t position) {
        static_cast<void>(table);
        static_cast<void>(column);
        static_cast<void>(position);
    }

    /// @brief The text a column's header draws: its label and its sort mark.
    /// @param table  The table.
    /// @param column The column's index among the table's columns.
    /// @return The text; empty when the probe reads none.
    [[nodiscard]] virtual std::string headerText(Widget const& table, std::size_t column) {
        static_cast<void>(table);
        static_cast<void>(column);
        return {};
    }

    /// @brief What assistive technology reads as a column header's name.
    /// @param table  The table.
    /// @param column The column's index among the table's columns.
    /// @return The name; empty when the probe reads none.
    [[nodiscard]] virtual std::string headerName(Widget const& table, std::size_t column) {
        static_cast<void>(table);
        static_cast<void>(column);
        return {};
    }

    /// @brief What assistive technology reads as a column header's description.
    /// @param table  The table.
    /// @param column The column's index among the table's columns.
    /// @return The description; empty when it has none or the probe reads none.
    [[nodiscard]] virtual std::string headerDescription(Widget const& table, std::size_t column) {
        static_cast<void>(table);
        static_cast<void>(column);
        return {};
    }

    /// @brief Presses a filterable column's filter button in its header, as a user would.
    /// @param table  The table.
    /// @param column The column's index among the table's columns.
    virtual void pressFilter(Widget& table, std::size_t column) {
        static_cast<void>(table);
        static_cast<void>(column);
    }

    /// @brief Presses a column group's filter button in the group row, as a user would.
    /// @param table The table.
    /// @param group The group's index among the table's column groups.
    virtual void pressGroupFilter(Widget& table, std::size_t group) {
        static_cast<void>(table);
        static_cast<void>(group);
    }

    /// @brief What the backend's `copyText` last put on the clipboard, read back from where it wrote it.
    /// @return The text; empty before any, or when the probe reads none.
    [[nodiscard]] virtual std::string clipboardText() { return {}; }

    /// @brief The row a table shows as the one a linked view highlights (`TableWidget::setHighlightedRow`), read from
    ///        its mark, which is neither the selection's nor the focus's.
    /// @param table The table.
    /// @return The row's position; none when no row carries the mark, or when the probe reads none.
    [[nodiscard]] virtual std::optional<std::size_t> highlightedRow(Widget const& table) {
        static_cast<void>(table);
        return std::nullopt;
    }
};

/// @brief One scripted case.
struct ConformanceCase {
    /// @brief What the case checks; unique among the cases.
    std::string_view name;
    /// @brief Runs the case on a fresh probe.
    std::function<std::optional<std::string>(ConformanceProbe&)> run;
};

namespace detail {

/// @brief Collects a case's checks and keeps the first failure, so a case reads top to bottom.
class Checks {
public:
    /// @brief Checks that a text is what it should be.
    /// @param what What is checked, for the message.
    /// @param expected The text it should be.
    /// @param actual The text it is.
    void text(std::string_view what, std::string_view expected, std::string_view actual) {
        if (expected != actual) {
            fail(std::string{what} + ": expected '" + std::string{expected} + "', got '" + std::string{actual} + "'");
        }
    }

    /// @brief Checks a condition.
    /// @param holds The condition.
    /// @param what The failure message when it does not hold.
    void that(bool holds, std::string_view what) {
        if (!holds) {
            fail(std::string{what});
        }
    }

    /// @brief The case's verdict.
    /// @return `nullopt` when every check held, else the first failure.
    [[nodiscard]] std::optional<std::string> result() const { return _failure; }

private:
    void fail(std::string message) {
        if (!_failure.has_value()) {
            _failure = std::move(message);
        }
    }

    std::optional<std::string> _failure;
};

/// @brief A row of the ForEach and Table cases.
struct Entry {
    /// @brief The row's key.
    std::int64_t id = 0;
    /// @brief The text the row shows.
    std::string label;

    /// @brief Memberwise equality.
    /// @return Whether both fields match.
    bool operator==(Entry const&) const = default;
};

/// @brief A ForEach of Texts, one per entry, keyed by id.
/// @param rows The entries; must outlive the node's mounts.
/// @param builds Counts the row views built, when not null; must outlive the node's mounts.
/// @return The node.
[[nodiscard]] inline Node entryList(reactive::Signal<std::vector<Entry>> const& rows, int* builds = nullptr) {
    return ui::forEach<Entry>(
        rows, [](Entry const& entry) { return Key{entry.id}; },
        [builds](reactive::Signal<Entry> const& entry) {
            if (builds != nullptr) {
                ++*builds;
            }
            return ui::text({.text = [&entry] { return entry.get().label; }});
        });
}

/// @brief A one-column Table of entries, keyed by id, whose cell is a Text of the label.
/// @param rows The entries; must outlive the node's mounts.
/// @param options Selection, activation and `Common`.
/// @param sortable Whether the column is sortable.
/// @return The node.
[[nodiscard]] inline Node entryTable(reactive::Signal<std::vector<Entry>> const& rows, TableOptions options,
                                     bool sortable = false) {
    return ui::table<Entry>(
        {{.label = "Name", .sortable = sortable}}, [&rows] { return rows.get(); },
        [](Entry const& entry) { return Key{entry.id}; },
        [](reactive::Signal<Entry> const& entry) {
            return std::vector<Node>{ui::text({.text = [&entry] { return entry.get().label; }})};
        },
        std::move(options));
}

/// @brief A widget as a container.
/// @param widget The widget.
/// @return It, or null when it is not a `ContainerWidget`.
[[nodiscard]] inline ContainerWidget const* asContainer(Widget const& widget) {
    return dynamic_cast<ContainerWidget const*>(&widget);
}

/// @brief The root widget of a mounted container node, as the container it is.
///
/// The root of a mounted Switch, Tabs, Column, ForEach or Dialog is the widget the backend's `createSlot`,
/// `createTabs`, `createStack` or `createDialog` returned, and each of those is a `ContainerWidget` by its declared
/// type, so the downcast cannot fail for any backend that compiles.
/// @param view The mount, of a container node.
/// @return The root widget as a container.
[[nodiscard]] inline ContainerWidget const& rootContainer(Mounted const& view) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast): a container by the factory's type, see above
    return static_cast<ContainerWidget const&>(view.root());
}

/// @brief A child of a widget that should be a container.
/// @param probe The backend under test.
/// @param parent The widget; null, or a widget that is no container, has no children.
/// @param index The position.
/// @return The child, or null.
[[nodiscard]] inline Widget* childOf(ConformanceProbe& probe, Widget const* parent, std::size_t index) {
    ContainerWidget const* const container = parent == nullptr ? nullptr : asContainer(*parent);
    return container == nullptr ? nullptr : probe.childAt(*container, index);
}

/// @brief The texts of a container's children, joined by commas.
/// @param probe The backend under test.
/// @param container The container.
/// @return For example `a,b,c`; a missing child reads `<null>`.
[[nodiscard]] inline std::string childTexts(ConformanceProbe& probe, ContainerWidget const& container) {
    std::string texts;
    for (std::size_t i = 0; i < probe.childCount(container); ++i) {
        if (i != 0) {
            texts += ',';
        }
        Widget const* const child = probe.childAt(container, i);
        texts += child == nullptr ? std::string{"<null>"} : probe.textOf(*child);
    }
    return texts;
}

/// @brief The texts of the rows an `entryTable` shows as selected, joined by commas.
/// @param probe The backend under test.
/// @param table The table.
/// @return For example `a,c`; a row without a first cell reads `<null>`.
[[nodiscard]] inline std::string selectedTexts(ConformanceProbe& probe, Widget const& table) {
    std::string texts;
    for (std::size_t const row : probe.selectedRows(table)) {
        if (!texts.empty()) {
            texts += ',';
        }
        Widget const* const cell = childOf(probe, childOf(probe, &table, row), 0);
        texts += cell == nullptr ? std::string{"<null>"} : probe.textOf(*cell);
    }
    return texts;
}

/// @brief Keys as text, for a failure message.
/// @param keys The keys.
/// @return For example `1,"b"`.
[[nodiscard]] inline std::string keyTexts(std::vector<Key> const& keys) {
    std::string texts;
    for (Key const& key : keys) {
        if (!texts.empty()) {
            texts += ',';
        }
        if (auto const* const number = std::get_if<std::int64_t>(&key); number != nullptr) {
            texts += std::to_string(*number);
        } else {
            texts += '"' + std::get<std::string>(key) + '"';
        }
    }
    return texts;
}

/// @brief Case: a constant Text shows its text.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> textShowsItsText(ConformanceProbe& probe) {
    Mounted const view{probe.runtime(), probe.backend(), ui::text({.text = "hello"})};
    probe.settle();
    Checks checks;
    checks.text("a constant Text", "hello", probe.textOf(view.root()));
    return checks.result();
}

/// @brief Case: a bound Text follows its signal, once per batch, and not for an equal write.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> boundTextUpdatesOncePerChange(ConformanceProbe& probe) {
    reactive::Runtime& runtime = probe.runtime();
    reactive::Signal<std::string> word{runtime, "one"};
    int evaluations = 0;
    Mounted const view{runtime, probe.backend(), ui::text({.text = [&word, &evaluations] {
                           ++evaluations;
                           return word.get();
                       }})};
    probe.settle();
    Checks checks;
    checks.text("a bound Text", "one", probe.textOf(view.root()));
    runtime.batch([&word] {
        word.set("two");
        word.set("three");
    });
    probe.settle();
    checks.text("a bound Text after a batch of two writes", "three", probe.textOf(view.root()));
    word.set("three");
    probe.settle();
    checks.that(evaluations == 2, "the binding ran " + std::to_string(evaluations) +
                                      " times; expected once at mount and once for the batch");
    return checks.result();
}

/// @brief Case: `visible` and `enabled` follow their bindings.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> visibleAndEnabledFollowBindings(ConformanceProbe& probe) {
    reactive::Signal<bool> shown{probe.runtime(), true};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::button({.label = "Go",
                                   .common = {.visible = [&shown] { return shown.get(); },
                                              .enabled = [&shown] { return shown.get(); }}})};
    probe.settle();
    Checks checks;
    checks.that(probe.visibleOf(view.root()), "a Button bound visible=true is hidden");
    checks.that(probe.enabledOf(view.root()), "a Button bound enabled=true is disabled");
    shown.set(false);
    probe.settle();
    checks.that(!probe.visibleOf(view.root()), "a Button bound visible=false is shown");
    checks.that(!probe.enabledOf(view.root()), "a Button bound enabled=false is enabled");
    return checks.result();
}

/// @brief Case: a click runs the button's action once, and what it wrote reaches the screen.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> clickReachesAction(ConformanceProbe& probe) {
    reactive::Signal<int> clicks{probe.runtime(), 0};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::button({.label = [&clicks] { return "clicked " + std::to_string(clicks.get()); },
                                   .onClick = [&clicks] { clicks.set(clicks.peek() + 1); }})};
    probe.settle();
    probe.click(view.root());
    probe.settle();
    Checks checks;
    checks.that(clicks.peek() == 1, "one click ran the action " + std::to_string(clicks.peek()) + " times");
    checks.text("the label bound to the click count", "clicked 1", probe.textOf(view.root()));
    return checks.result();
}

/// @brief Case: typing reaches `onChange`; a value set by the application is shown and not reported back.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> typingWithoutEcho(ConformanceProbe& probe) {
    reactive::Signal<std::string> name{probe.runtime(), ""};
    int changes = 0;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::textInput({.value = [&name] { return name.get(); },
                                      .onChange =
                                          [&name, &changes](std::string text) {
                                              ++changes;
                                              name.set(std::move(text));
                                          }})};
    probe.settle();
    probe.type(view.root(), "abc");
    probe.settle();
    Checks checks;
    checks.that(changes >= 1, "typing did not reach onChange");
    checks.text("the value after typing", "abc", name.peek());
    checks.text("the field after typing", "abc", probe.textOf(view.root()));
    int const typed = changes;
    name.set("xyz");
    probe.settle();
    checks.text("the field after the application set a value", "xyz", probe.textOf(view.root()));
    checks.that(changes == typed, "a value set by the application was reported through onChange");
    return checks.result();
}

/// @brief Case: a Switch shows the selected case, nothing for a key without one, and remounts on a change.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> switchShowsSelectedCase(ConformanceProbe& probe) {
    reactive::Signal<std::int64_t> which{probe.runtime(), 0};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::switchOf({.selector = [&which] { return Key{which.get()}; },
                                     .cases = {{.key = Key{std::int64_t{0}}, .node = ui::text({.text = "zero"})},
                                               {.key = Key{std::int64_t{1}}, .node = ui::text({.text = "one"})}}})};
    probe.settle();
    ContainerWidget const& slot = rootContainer(view);
    Checks checks;
    checks.text("the case for key 0", "zero", childTexts(probe, slot));
    which.set(1);
    probe.settle();
    checks.text("the case for key 1", "one", childTexts(probe, slot));
    which.set(7);
    probe.settle();
    checks.that(probe.childCount(slot) == 0, "a key with no case and no fallback still shows a child");
    which.set(0);
    probe.settle();
    checks.text("the case for key 0 again", "zero", childTexts(probe, slot));
    return checks.result();
}

/// @brief Case: Tabs mount a page on its first selection, keep it, and show only the selected one.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> tabsMountPagesLazily(ConformanceProbe& probe) {
    reactive::Signal<std::size_t> selected{probe.runtime(), 0};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::tabs({.tabs = {{.label = "A", .node = ui::text({.text = "first"})},
                                          {.label = "B", .node = ui::text({.text = "second"})}},
                                 .selected = [&selected] { return selected.get(); },
                                 .onSelect = [&selected](std::size_t index) { selected.set(index); }})};
    probe.settle();
    ContainerWidget const& bar = rootContainer(view);
    Checks checks;
    checks.that(probe.childCount(bar) == 1, "Tabs mounted a page that was never selected");
    selected.set(1);
    probe.settle();
    checks.that(probe.childCount(bar) == 2, "selecting a tab did not mount its page");
    Widget const* const first = probe.childAt(bar, 0);
    Widget const* const second = probe.childAt(bar, 1);
    checks.that(first != nullptr && !probe.visibleOf(*first), "the unselected tab's page is shown");
    checks.that(second != nullptr && probe.visibleOf(*second), "the selected tab's page is hidden");
    selected.set(0);
    probe.settle();
    // Read again rather than through `first`: a backend that destroyed the page would leave that pointer dangling.
    checks.that(probe.childCount(bar) == 2, "re-selecting a tab mounted its page again");
    Widget const* const reselected = probe.childAt(bar, 0);
    checks.that(reselected != nullptr && probe.visibleOf(*reselected), "the re-selected tab's page is hidden");
    return checks.result();
}

/// @brief Case: relabelled tabs keep the highlighted tab and its page. With B highlighted and its page shown, a new
///        caption for B leaves B highlighted under the new caption, and B's page the one visible.
///
/// The tab count stays the same, so a backend must replace the captions in place: one that rebuilds its tab buttons
/// loses the highlight, and one that ignores a second `setTabs` keeps the old caption.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> relabelledTabsKeepHighlight(ConformanceProbe& probe) {
    reactive::Signal<std::size_t> selected{probe.runtime(), 0};
    reactive::Signal<std::string> caption{probe.runtime(), "B"};
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::tabs({.tabs = {{.label = "A", .node = ui::text({.text = "first"})},
                           {.label = [&caption] { return caption.get(); }, .node = ui::text({.text = "second"})}},
                  .selected = [&selected] { return selected.get(); },
                  .onSelect = [&selected](std::size_t index) { selected.set(index); }})};
    probe.settle();
    selected.set(1);
    probe.settle();
    ContainerWidget const& bar = rootContainer(view);
    Checks checks;
    checks.text("the highlighted tab before the relabel", "B", probe.textOf(bar));
    caption.set("B \u00b7 3");
    probe.settle();
    checks.text("the highlighted tab after the relabel", "B \u00b7 3", probe.textOf(bar));
    checks.that(probe.childCount(bar) == 2, "a relabel mounted or dropped a page");
    Widget const* const first = probe.childAt(bar, 0);
    Widget const* const second = probe.childAt(bar, 1);
    checks.that(first != nullptr && !probe.visibleOf(*first), "a relabel showed the page of a tab not highlighted");
    checks.that(second != nullptr && probe.visibleOf(*second), "a relabel hid the highlighted tab's page");
    return checks.result();
}

/// @brief Case: a ForEach updates a row whose key stays in place, keeping its widget and not building its view
///        again.
///
/// The build count is the deciding check: a widget address alone cannot tell a kept widget from a new one that the
/// allocator placed where the old one was.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> forEachUpdatesInPlace(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> rows{probe.runtime(), {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}}};
    int builds = 0;
    Mounted const view{probe.runtime(), probe.backend(), entryList(rows, &builds)};
    probe.settle();
    ContainerWidget const& list = rootContainer(view);
    Widget const* const before = probe.childAt(list, 0);
    rows.set({{.id = 1, .label = "a2"}, {.id = 2, .label = "b"}});
    probe.settle();
    Checks checks;
    checks.that(builds == 2, "updating a kept row built its view again: " + std::to_string(builds) +
                                 " row views built for two keys");
    checks.that(probe.childAt(list, 0) == before, "updating a kept row replaced its widget");
    checks.text("the rows after an update", "a2,b", childTexts(probe, list));
    return checks.result();
}

/// @brief Case: a ForEach follows inserts, removals and reorders.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> forEachInsertsRemovesReorders(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> rows{
        probe.runtime(), {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}}};
    Mounted const view{probe.runtime(), probe.backend(), entryList(rows)};
    probe.settle();
    ContainerWidget const& list = rootContainer(view);
    Checks checks;
    checks.text("the rows as mounted", "a,b,c", childTexts(probe, list));
    rows.set({{.id = 3, .label = "c"}, {.id = 1, .label = "a"}});
    probe.settle();
    checks.text("the rows after removing b and moving c first", "c,a", childTexts(probe, list));
    rows.set({{.id = 3, .label = "c"}, {.id = 4, .label = "d"}, {.id = 1, .label = "a"}});
    probe.settle();
    checks.text("the rows after inserting d in the middle", "c,d,a", childTexts(probe, list));
    return checks.result();
}

/// @brief Case: a widget moved among its siblings keeps its native state; here, the text a user typed into a field.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> movedRowKeepsNativeState(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> rows{
        probe.runtime(), {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}}};
    // The field's text is the widget's own: no binding sets it after the mount, so only the user's typing does.
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::forEach<Entry>(
                           rows, [](Entry const& entry) { return Key{entry.id}; },
                           [](reactive::Signal<Entry> const& entry) {
                               return ui::textInput({.placeholder = [&entry] { return entry.get().label; }});
                           })};
    probe.settle();
    ContainerWidget const& list = rootContainer(view);
    Widget* const field = probe.childAt(list, 0);
    if (field == nullptr) {
        return "a ForEach of text fields shows no first field";
    }
    probe.type(*field, "edited");
    probe.settle();
    Checks checks;
    checks.text("the fields after typing into the first", "edited,,", childTexts(probe, list));
    rows.set({{.id = 2, .label = "b"}, {.id = 3, .label = "c"}, {.id = 1, .label = "a"}});
    probe.settle();
    checks.that(probe.childAt(list, 2) == field, "moving a row replaced its widget");
    checks.text("the fields after moving the edited one last; moveChild must keep a widget's native state", ",,edited",
                childTexts(probe, list));
    return checks.result();
}

/// @brief Case: content that moves to another container keeps its widgets and the text a user typed, and the field
///        does not take the move for being left.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> movedContentKeepsNativeState(ConformanceProbe& probe) {
    reactive::Signal<bool> beside{probe.runtime(), false};
    int commits = 0;
    auto const content = std::make_shared<MovingContent const>(
        MovingContent{.node = ui::textInput({.onCommit = [&commits](std::string const&) { ++commits; }})});
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column(
            {.children = {ui::moving({.content = content, .order = 0, .when = [&beside] { return beside.get(); }}),
                          ui::moving({.content = content, .order = 1})}})};
    probe.settle();
    ContainerWidget const& column = rootContainer(view);
    auto const* const first = dynamic_cast<ContainerWidget*>(probe.childAt(column, 0));
    auto const* const second = dynamic_cast<ContainerWidget*>(probe.childAt(column, 1));
    if (first == nullptr || second == nullptr || probe.childCount(*second) != 1) {
        return "two places of one content do not show it in the one that holds";
    }
    Widget* const field = probe.childAt(*second, 0);
    probe.type(*field, "edited");
    probe.settle();
    commits = 0;
    Checks checks;
    beside.set(true);
    probe.settle();
    checks.that(probe.childCount(*second) == 0, "the container it was taken from still holds the content");
    checks.that(probe.childAt(*first, 0) == field, "moving the content replaced its widget");
    checks.text("the field after it moved; takeChild must keep a widget's native state", "edited",
                childTexts(probe, *first));
    beside.set(false);
    probe.settle();
    checks.text("the field after it moved back", "edited", childTexts(probe, *second));
    checks.that(commits == 0, "a field that moved committed what was typed as if it had been left");
    return checks.result();
}

/// @brief Case: a Dialog holds its content only while it is open.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dialogHoldsContentWhileOpen(ConformanceProbe& probe) {
    reactive::Signal<bool> open{probe.runtime(), false};
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::dialog(
            {.open = [&open] { return open.get(); }, .title = "Confirm", .child = ui::text({.text = "inside"})})};
    probe.settle();
    ContainerWidget const& dialog = rootContainer(view);
    Checks checks;
    checks.that(probe.childCount(dialog) == 0, "a closed Dialog holds content");
    open.set(true);
    probe.settle();
    checks.text("an open Dialog's content", "inside", childTexts(probe, dialog));
    open.set(false);
    probe.settle();
    checks.that(probe.childCount(dialog) == 0, "a Dialog closed again still holds content");
    return checks.result();
}

/// @brief Case: a new dialog is closed, and a closed dialog takes no input, neither a dismissal nor a click on a
///        child; an open one takes both.
///
/// Built through the backend directly: a mount opens or closes every dialog it makes, and mounts a dialog's content
/// only while it is open, so neither a new dialog nor a closed one with children can be reached through it.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> closedDialogTakesNoInput(ConformanceProbe& probe) {
    int clicks = 0;
    int dismissals = 0;
    std::unique_ptr<DialogWidget> const dialog = probe.backend().createDialog(nullptr);
    dialog->setTitle("Confirm");
    dialog->setOnDismiss([&dismissals] { ++dismissals; });
    std::unique_ptr<ButtonWidget> const button = probe.backend().createButton(dialog.get());
    button->setLabel("OK");
    button->setOnClick([&clicks] { ++clicks; });
    probe.settle();
    probe.click(*button);
    probe.dismiss(*dialog);
    probe.settle();
    Checks checks;
    checks.that(clicks == 0, "a click reached a button inside a new dialog; a new dialog is closed");
    checks.that(dismissals == 0, "a new dialog was dismissed; a new dialog is closed");
    dialog->setOpen(true);
    probe.settle();
    probe.click(*button);
    probe.settle();
    checks.that(clicks == 1,
                "a click on a button inside an open dialog ran its action " + std::to_string(clicks) + " times");
    probe.dismiss(*dialog);
    probe.settle();
    checks.that(dismissals == 1,
                "dismissing an open dialog called onDismiss " + std::to_string(dismissals) + " times");
    dialog->setOpen(false);
    probe.settle();
    probe.click(*button);
    probe.dismiss(*dialog);
    probe.settle();
    checks.that(clicks == 1, "a click reached a button inside a closed dialog");
    checks.that(dismissals == 1, "a closed dialog was dismissed");
    return checks.result();
}

/// @brief Case: a widget inside a hidden, disabled or collapsed container takes no input — no click, edit, drag or
///        row selection — and takes it again once the container is shown, enabled and expanded.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> unreachableWidgetsTakeNoInput(ConformanceProbe& probe) {
    reactive::Runtime& runtime = probe.runtime();
    reactive::Signal<bool> hidden{runtime, false};
    reactive::Signal<bool> disabled{runtime, false};
    reactive::Signal<bool> collapsed{runtime, false};
    reactive::Signal<std::vector<Entry>> const rows{runtime, {{.id = 1, .label = "r1"}, {.id = 2, .label = "r2"}}};
    int clicks = 0;
    int edits = 0;
    int drops = 0;
    int selections = 0;
    // Every gate sits at least two levels above the widgets it gates, so a backend that consults only a widget's
    // direct parent fails: an outer Column hides or disables, a Panel inside it collapses, and an inner Column
    // holds the widgets.
    Node const widgets = ui::column(
        {.children = {ui::button({.label = "Go", .onClick = [&clicks] { ++clicks; }}),
                      ui::textInput({.onChange = [&edits](std::string const&) { ++edits; }}),
                      ui::text({.text = "card", .common = {.dragKey = std::optional<Key>{Key{std::int64_t{7}}}}}),
                      entryTable(rows, {.selectionMode = SelectionMode::Single,
                                        .onSelectionChange = [&selections](std::vector<Key> const&, SelectionChange) {
                                            ++selections;
                                        }})}});
    Mounted const gated{runtime, probe.backend(),
                        ui::column({.children = {ui::panel({.title = "Outer",
                                                            .child = widgets,
                                                            .collapsible = true,
                                                            .collapsed = [&collapsed] { return collapsed.get(); }})},
                                    .common = {.visible = [&hidden] { return !hidden.get(); },
                                               .enabled = [&disabled] { return !disabled.get(); }}})};
    Mounted const target{
        runtime, probe.backend(),
        ui::panel({.title = "Target", .common = {.onDrop = [&drops](Key const&, DropPosition) { ++drops; }}})};
    probe.settle();
    Widget const* const column = childOf(probe, childOf(probe, &gated.root(), 0), 0);
    Widget* const button = childOf(probe, column, 0);
    Widget* const field = childOf(probe, column, 1);
    Widget* const card = childOf(probe, column, 2);
    Widget* const table = childOf(probe, column, 3);
    if (button == nullptr || field == nullptr || card == nullptr || table == nullptr) {
        return "a Column in a Panel in a Column does not show the inner Column's four children";
    }

    struct Gate {
        std::string_view name;
        reactive::Signal<bool>* flag;
    };
    std::array<Gate, 3> const gates{{{.name = "hidden", .flag = &hidden},
                                     {.name = "disabled", .flag = &disabled},
                                     {.name = "collapsed", .flag = &collapsed}}};
    std::size_t row = 1;  // each round selects the row not selected yet, so a reachable table reports a change
    std::string text = "a";
    Checks checks;
    for (Gate const& gate : gates) {
        std::string const where = " inside a " + std::string{gate.name} + " container";
        auto const act = [&] {
            probe.click(*button);
            probe.type(*field, text);
            probe.drag(*card, target.root());
            probe.selectRows(*table, {row});
            probe.settle();
        };
        gate.flag->set(true);
        probe.settle();
        std::array<int, 4> const before{clicks, edits, drops, selections};
        act();
        checks.that(clicks == before.at(0), "a click reached a button" + where);
        checks.that(edits == before.at(1), "typing reached a text field" + where);
        checks.that(drops == before.at(2), "a widget" + where + " was dragged and dropped");
        checks.that(selections == before.at(3), "a row selection reached a table" + where);
        gate.flag->set(false);
        probe.settle();
        act();
        std::string const again = " once its container was no longer " + std::string{gate.name};
        checks.that(clicks == before.at(0) + 1, "a click did not reach a button" + again);
        checks.that(edits > before.at(1), "typing did not reach a text field" + again);
        checks.that(drops == before.at(2) + 1, "a drag did not deliver its key" + again);
        checks.that(selections == before.at(3) + 1, "a row selection did not reach a table" + again);
        row = 1 - row;
        text += "b";
    }
    return checks.result();
}

/// @brief Case: a setter given the text a field already shows changes nothing; in particular the cursor stays.
///
/// Built through the backend directly, so the setter is called with the shown text on purpose: a mount sends no such
/// call for an accepted edit, but a re-assertion of a transformed one, or another renderer, may.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> unchangedTextKeepsCursor(ConformanceProbe& probe) {
    std::unique_ptr<TextInputWidget> const field = probe.backend().createTextInput(nullptr, TextInputMode::SingleLine);
    probe.settle();
    probe.type(*field, "abc");
    probe.moveCursor(*field, 1);
    probe.settle();
    Checks checks;
    checks.that(probe.cursorOf(*field) == 1,
                "moving the cursor to 1 left it at " + std::to_string(probe.cursorOf(*field)));
    field->setText("abc");
    probe.settle();
    checks.text("the field after setText with the text it shows", "abc", probe.textOf(*field));
    checks.that(probe.cursorOf(*field) == 1, "setText with the text the field shows moved the cursor from 1 to " +
                                                 std::to_string(probe.cursorOf(*field)));
    return checks.result();
}

/// @brief Case: `setCursor` moves a field's cursor to a byte offset, clamps it to the text's end, and moves an
///        offset inside a UTF-8 sequence back to the start of its code point.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> setCursorMovesTheCursor(ConformanceProbe& probe) {
    std::unique_ptr<TextInputWidget> const field = probe.backend().createTextInput(nullptr, TextInputMode::Multiline);
    field->setText("ab\ncd");
    probe.settle();
    Checks checks;
    field->setCursor(3);
    probe.settle();
    checks.that(probe.cursorOf(*field) == 3,
                "setCursor(3) left the cursor at " + std::to_string(probe.cursorOf(*field)));
    field->setCursor(99);
    probe.settle();
    checks.that(probe.cursorOf(*field) == 5,
                "setCursor past the end left the cursor at " + std::to_string(probe.cursorOf(*field)));
    // A character before the target that takes several bytes: a backend counting in another unit must convert.
    field->setText("\xC3\xA9\ncd");
    probe.settle();
    field->setCursor(3);
    probe.settle();
    checks.that(probe.cursorOf(*field) == 3, "setCursor(3) after a two-byte character left the cursor at " +
                                                 std::to_string(probe.cursorOf(*field)));
    // An offset inside the two-byte character moves back to its start.
    field->setCursor(1);
    probe.settle();
    checks.that(probe.cursorOf(*field) == 0, "setCursor(1) inside a two-byte character left the cursor at " +
                                                 std::to_string(probe.cursorOf(*field)));
    return checks.result();
}

/// @brief Case: an edit the document refuses snaps back, and one it transforms shows the transform.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> textInputIsControlled(ConformanceProbe& probe) {
    reactive::Signal<std::string> name{probe.runtime(), "kept"};
    bool refuse = true;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::textInput({.value = [&name] { return name.get(); },
                                      .onChange =
                                          [&name, &refuse](std::string text) {
                                              if (!refuse) {
                                                  std::ranges::transform(text, text.begin(), [](char character) {
                                                      return character >= 'a' && character <= 'z'
                                                                 ? static_cast<char>(character - 'a' + 'A')
                                                                 : character;
                                                  });
                                                  name.set(std::move(text));
                                              }
                                          }})};
    probe.settle();
    Checks checks;
    probe.type(view.root(), "typed");
    probe.settle();
    checks.text("the field after an edit the document refused", "kept", probe.textOf(view.root()));
    refuse = false;
    // A character past `z`, and a capital, are left as they are.
    probe.type(view.root(), "ty~Ped");
    probe.settle();
    checks.text("the field after an edit the document upper-cased", "TY~PED", probe.textOf(view.root()));
    checks.text("the value after an edit the document upper-cased", "TY~PED", name.peek());
    return checks.result();
}

/// @brief Case: a dialog the user dismisses but the document keeps open is shown again, with its content.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> refusedDismissalKeepsDialogOpen(ConformanceProbe& probe) {
    reactive::Signal<bool> const open{probe.runtime(), true};
    int dismissals = 0;
    int clicks = 0;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::dialog({.open = [&open] { return open.get(); },
                                   .title = "Confirm",
                                   .child = ui::button({.label = "OK", .onClick = [&clicks] { ++clicks; }}),
                                   .onDismiss = [&dismissals] { ++dismissals; }})};
    probe.settle();
    ContainerWidget const& dialog = rootContainer(view);
    probe.dismiss(view.root());
    probe.settle();
    Checks checks;
    checks.that(dismissals == 1, "dismissing the dialog called onDismiss " + std::to_string(dismissals) + " times");
    Widget* const button = probe.childAt(dialog, 0);
    checks.that(button != nullptr, "a dialog kept open lost its content");
    if (button != nullptr) {
        probe.click(*button);
        probe.settle();
    }
    checks.that(clicks == 1, "a click inside a dialog the document kept open ran its action " +
                                 std::to_string(clicks) + " times; the dialog did not open again");
    return checks.result();
}

/// @brief The image source `settersCallNoHandler` shows in @p phase: loading, failed and ready in turn. The ready
///        picture is bytes no decoder reads, which a backend shows as failed and which none of them may report as a
///        press.
/// @param phase The phase.
/// @return The source.
[[nodiscard]] inline ImageSource phasedImageSource(int phase) {
    switch (phase % 3) {
        case 0:
            return ImageSource{};
        case 1:
            return ImageSource{.state = ImageSource::State::Failed, .reason = "p" + std::to_string(phase)};
        default:
            return ImageSource{
                .state = ImageSource::State::Ready, .bytes = imageBytes("not a picture"), .mediaType = "image/png"};
    }
}

/// @brief The selection `settersCallNoHandler` requests in @p phase: a key the rows lack, then two they hold.
/// @param phase The phase.
/// @return The requested keys.
[[nodiscard]] inline std::vector<Key> phasedSelection(int phase) {
    if (phase < 2) {
        return {Key{std::int64_t{3}}};
    }
    return {Key{std::int64_t{1}}, Key{std::int64_t{2}}};
}

/// @brief The sort `settersCallNoHandler` requests: the first column descending, or none.
/// @param descending Whether to sort.
/// @return The requested sort.
[[nodiscard]] inline std::vector<TableSort> phasedSort(bool descending) {
    if (descending) {
        return {TableSort{.column = 0, .direction = SortDirection::Descending}};
    }
    return {};
}

/// @brief Case: no setter calls a handler. Setting a value, replacing options, items or rows, requesting a selection,
///        opening or closing — none of it is a user's doing, so none of it reaches `onChange`, `onToggle`,
///        `onSelect`, `onSelectionChange` and the like.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> settersCallNoHandler(ConformanceProbe& probe) {
    using Options = std::vector<SelectOption>;
    using std::chrono::milliseconds;
    reactive::Runtime& runtime = probe.runtime();
    reactive::Signal<int> phase{runtime, 0};
    reactive::Signal<std::vector<Entry>> rows{runtime, {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}}};
    std::vector<std::string> fired;
    auto const note = [&fired](std::string_view handler) {
        return [&fired, handler](auto const&...) { fired.emplace_back(handler); };
    };
    auto const odd = [&phase] { return phase.get() % 2 == 1; };
    auto const instant = [odd, &phase] {
        using Instant = std::chrono::sys_time<milliseconds>;
        return odd() ? std::optional<morph::time::Timestamp>{morph::time::DateTime{Instant{milliseconds{phase.get()}}}}
                     : std::nullopt;
    };
    Mounted const view{
        runtime, probe.backend(),
        ui::column(
            {.children = {
                 ui::textInput({.value = [&phase] { return "v" + std::to_string(phase.get()); },
                                .onChange = note("TextInput onChange"),
                                .onSubmit = note("TextInput onSubmit"),
                                .onCommit = note("TextInput onCommit")}),
                 ui::checkbox({.label = "c", .checked = odd, .onToggle = note("Checkbox onToggle")}),
                 // The requested key is 2, then 1; the options hold 2 in odd phases only, so setOptions
                 // re-resolves the request, which is not a user's choice either.
                 ui::select(
                     {.options =
                          [odd] {
                              // Built up by name rather than as two braced lists in a conditional, whose backing
                              // arrays GCC's dangling-pointer analysis mistakes for escaping temporaries.
                              Options options;
                              options.push_back({.key = Key{std::int64_t{1}}, .label = "One"});
                              if (odd()) {
                                  options.push_back({.key = Key{std::int64_t{2}}, .label = "Two"});
                              }
                              return options;
                          },
                      .selected = [&phase] { return std::optional<Key>{Key{std::int64_t{phase.get() < 2 ? 2 : 1}}}; },
                      .onSelect = note("Select onSelect")}),
                 ui::menu({.items = {{.label = [&phase] { return "m" + std::to_string(phase.get()); },
                                      .onSelect = note("Menu item onSelect")}}}),
                 ui::slider({.value = [&phase] { return std::int64_t{phase.get()}; },
                             .onChange = note("Slider onChange"),
                             .onCommit = note("Slider onCommit")}),
                 ui::dateTimeInput({.value = instant, .onChange = note("DateTimeInput onChange")}),
                 ui::filePicker({.path = [&phase] { return "/p" + std::to_string(phase.get()); },
                                 .onPicked = note("FilePicker onPicked")}),
                 ui::image({.source = [&phase] { return phasedImageSource(phase.get()); },
                            .alt = [&phase] { return "alt" + std::to_string(phase.get()); },
                            .fit = ImageFit::Width,
                            .scale = [&phase] { return 1.0 + phase.get(); },
                            .regions =
                                [&phase] {
                                    return std::vector<ImageRegion>{
                                        {.id = "a", .x = 0, .y = 0, .width = 10.0 + phase.get(), .height = 10}};
                                },
                            .selectedRegion = [odd] { return odd() ? "a" : ""; },
                            .onRegion = note("Image onRegion"),
                            .onClick = note("Image onClick")}),
                 ui::colorInput({.value = [&phase] { return phase.get() % 2 == 1 ? "#336699" : "#cc9900"; },
                                 .swatches =
                                     [&phase] {
                                         return std::vector<ColorSwatch>{
                                             {.color = "#336699", .label = "Blue"},
                                             {.color = phase.get() % 2 == 1 ? "#000000" : "#ffffff"}};
                                     },
                                 .onChange = note("ColorInput onChange"),
                                 .onCommit = note("ColorInput onCommit")}),
                 ui::panel({.title = "p", .collapsible = true, .collapsed = odd, .onToggle = note("Panel onToggle")}),
                 ui::tabs({.tabs = {{.label = "A", .node = ui::text({.text = "first"})},
                                    {.label = "B", .node = ui::text({.text = "second"})}},
                           .selected = [odd] { return odd() ? std::size_t{1} : std::size_t{0}; },
                           .onSelect = note("Tabs onSelect")}),
                 ui::dialog({.open = odd, .title = "d", .onDismiss = note("Dialog onDismiss")}),
                 ui::chart({.data =
                                [&phase] {
                                    ChartData data;
                                    data.yMax = 4.0;
                                    data.summary = "c" + std::to_string(phase.get());
                                    return data;
                                }}),
                 entryTable(rows,
                            {.selectionMode = SelectionMode::Multiple,
                             .selection = [&phase] { return phasedSelection(phase.get()); },
                             .onSelectionChange = note("Table onSelectionChange"),
                             .sort = [odd] { return phasedSort(odd()); },
                             .onSort = note("Table onSort"),
                             .onActivate = note("Table onActivate")},
                            true),
             }})};
    // A field the cursor setters act on directly, with every handler a field has.
    std::unique_ptr<TextInputWidget> const area = probe.backend().createTextInput(nullptr, TextInputMode::Multiline);
    area->setOnChange(note("TextInput onChange"));
    area->setOnSubmit(note("TextInput onSubmit"));
    area->setOnCommit(note("TextInput onCommit"));
    area->setText("ab\ncd");
    probe.settle();
    for (int next = 1; next <= 3; ++next) {
        area->setCursor(static_cast<std::size_t>(next));
        area->revealCursor();
        phase.set(next);
        // Rows arriving with a requested key, and rows going away, re-mark the table without a user's doing.
        rows.set(next % 2 == 1 ? std::vector<Entry>{{.id = 2, .label = "b"}, {.id = 3, .label = "c"}}
                               : std::vector<Entry>{{.id = 1, .label = "a"}, {.id = 2, .label = "b"}});
        probe.settle();
    }
    std::string list;
    for (std::string const& handler : fired) {
        list += (list.empty() ? "" : ", ") + handler;
    }
    Checks checks;
    checks.that(fired.empty(), "a setter called a handler; only a user's action may: " + list);
    return checks.result();
}

/// @brief Case: a Select marks the requested key whenever its options contain it, whichever arrives first, and
///        remembers the request across options that lack it.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> selectReResolvesRequestedKey(ConformanceProbe& probe) {
    using Options = std::vector<SelectOption>;
    SelectOption const one{.key = Key{std::int64_t{1}}, .label = "One"};
    SelectOption const two{.key = Key{std::int64_t{2}}, .label = "Two"};
    SelectOption const three{.key = Key{std::int64_t{3}}, .label = "Three"};
    reactive::Signal<Options> options{probe.runtime(), Options{}};
    int choices = 0;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::select({.options = [&options] { return options.get(); },
                                   .selected = std::optional<Key>{two.key},
                                   .onSelect = [&choices](Key const&) { ++choices; }})};
    probe.settle();
    Checks checks;
    checks.text("a Select whose requested key came before any options", "", probe.textOf(view.root()));
    options.set({one, three});
    probe.settle();
    checks.text("a Select whose options lack the requested key", "", probe.textOf(view.root()));
    options.set({one, two});
    probe.settle();
    checks.text("a Select once options with the requested key arrived", "Two", probe.textOf(view.root()));
    options.set({one});
    probe.settle();
    checks.text("a Select whose new options lack the requested key", "", probe.textOf(view.root()));
    options.set({two, one});
    probe.settle();
    checks.text("a Select whose options bring the requested key back", "Two", probe.textOf(view.root()));
    checks.that(choices == 0, "re-marking the requested key called onSelect " + std::to_string(choices) + " times");
    return checks.result();
}

/// @brief Case: a Table in `Multiple` mode reports a user's change as exactly the existing rows now selected.
///
/// A requested key without a row stays requested through row changes and is marked when its row arrives, and a
/// row that goes is unmarked, all without a handler call; a user's change drops the requested keys without a row.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> tableReportsExistingSelectedRows(ConformanceProbe& probe) {
    reactive::Runtime& runtime = probe.runtime();
    std::vector<Entry> const three{{.id = 1, .label = "a"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}};
    std::vector<Entry> withNine = three;
    withNine.push_back({.id = 9, .label = "i"});
    reactive::Signal<std::vector<Entry>> rows{runtime, three};
    reactive::Signal<std::vector<Key>> selection{runtime, {Key{std::int64_t{2}}, Key{std::int64_t{9}}}};
    std::vector<std::vector<Key>> reports;
    // The selection is a slot, so the application writes what the user picked for the table to keep showing it.
    Mounted const view{runtime, probe.backend(),
                       entryTable(rows, {.selectionMode = SelectionMode::Multiple,
                                         .selection = [&selection] { return selection.get(); },
                                         .onSelectionChange =
                                             [&reports, &selection](std::vector<Key> keys, SelectionChange) {
                                                 reports.push_back(keys);
                                                 selection.set(std::move(keys));
                                             }})};
    probe.settle();
    Checks checks;
    checks.text("the rows marked for requested keys 2 and 9, with no row 9", "b", selectedTexts(probe, view.root()));
    rows.set(withNine);
    probe.settle();
    checks.text("the rows marked once row 9 arrived", "b,i", selectedTexts(probe, view.root()));
    rows.set(three);
    probe.settle();
    checks.text("the rows marked once row 9 went", "b", selectedTexts(probe, view.root()));
    rows.set(withNine);
    probe.settle();
    checks.text("the rows marked once row 9 returned", "b,i", selectedTexts(probe, view.root()));
    checks.that(reports.empty(), "rows arriving or going called onSelectionChange");
    rows.set(three);
    probe.settle();
    probe.selectRows(view.root(), {0, 2});
    probe.settle();
    checks.text("the rows marked after the user selected a and c", "a,c", selectedTexts(probe, view.root()));
    // A backend may report each step of the user's picking (a click, then a Ctrl-click), so only the last report
    // must be the whole selection; but no report may name a key without a row.
    bool const rowlessReported = std::ranges::any_of(reports, [](std::vector<Key> const& keys) {
        return std::ranges::any_of(keys, [](Key const& key) {
            return key != Key{std::int64_t{1}} && key != Key{std::int64_t{2}} && key != Key{std::int64_t{3}};
        });
    });
    std::vector<Key> last = reports.empty() ? std::vector<Key>{} : reports.back();
    std::ranges::sort(last);
    checks.that(!reports.empty(), "a user's selection of rows 1 and 3 did not call onSelectionChange");
    checks.that(!rowlessReported,
                "a user's selection, with key 9 requested and no row 9, reported a key without a row");
    checks.text("the last report of a user's selection of rows 1 and 3, with key 9 requested and no row 9", "1,3",
                keyTexts(last));
    rows.set(withNine);
    probe.settle();
    checks.text("the rows marked once row 9 arrived after the user's selection", "a,c",
                selectedTexts(probe, view.root()));
    return checks.result();
}

/// @brief Case: a Table shows the user's selection even when the application binds no selection.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> tableShowsUnboundUserSelection(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> rows{probe.runtime(), {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}}};
    int reports = 0;
    Mounted const view{
        probe.runtime(), probe.backend(),
        entryTable(rows, {.selectionMode = SelectionMode::Single,
                          .onSelectionChange = [&reports](std::vector<Key> const&, SelectionChange) { ++reports; }})};
    probe.settle();
    probe.selectRows(view.root(), {1});
    probe.settle();
    Checks checks;
    checks.that(reports == 1, "a user's selection called onSelectionChange " + std::to_string(reports) + " times");
    checks.text("the rows marked after the user selected b, with no selection bound", "b",
                selectedTexts(probe, view.root()));
    rows.set({{.id = 1, .label = "a"}, {.id = 2, .label = "b2"}});
    probe.settle();
    checks.text("the rows marked after the selected row was updated", "b2", selectedTexts(probe, view.root()));
    return checks.result();
}

/// @brief Case: a hidden Table cell keeps its column: it stays in its row, so the cells after it keep their places.
///
/// This checks the row's structure only; that the cells after it are drawn under their own headers is the
/// backend's own test to make.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> hiddenCellKeepsItsColumn(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), {{.id = 1, .label = "a"}}};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::table<Entry>(
                           {{.label = "Note"}, {.label = "Name"}}, [&rows] { return rows.get(); },
                           [](Entry const& entry) { return Key{entry.id}; },
                           [](reactive::Signal<Entry> const& entry) {
                               return std::vector<Node>{ui::text({.text = "note", .common = {.visible = false}}),
                                                        ui::text({.text = [&entry] { return entry.get().label; }})};
                           })};
    probe.settle();
    Widget const* const row = childOf(probe, &view.root(), 0);
    ContainerWidget const* const cells = row == nullptr ? nullptr : asContainer(*row);
    if (cells == nullptr) {
        return "a Table with one row shows no row container";
    }
    Checks checks;
    checks.text("the cells of a row whose first cell is hidden", "note,a", childTexts(probe, *cells));
    Widget const* const first = probe.childAt(*cells, 0);
    checks.that(first != nullptr && !probe.visibleOf(*first), "the hidden cell is shown");
    return checks.result();
}

/// @brief Case: no handler runs after its widget's destructor returned, even for input that arrived before.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> noHandlerAfterDestruction(ConformanceProbe& probe) {
    int clicks = 0;
    std::optional<Mounted> view;
    view.emplace(probe.runtime(), probe.backend(), ui::button({.label = "Go", .onClick = [&clicks] { ++clicks; }}));
    probe.settle();
    probe.click(view->root());
    probe.settle();
    Checks checks;
    checks.that(clicks == 1, "a click ran the action " + std::to_string(clicks) + " times");
    probe.click(view->root());
    int const before = clicks;
    view.reset();
    probe.settle();
    checks.that(clicks == before, "a click's handler ran after the button was destroyed");
    return checks.result();
}

/// @brief What `LifeSentinel` reports about the handler that holds it.
struct HandlerLife {
    /// @brief The sentinel inside the handler while that handler runs; null otherwise.
    void const* running = nullptr;
    /// @brief Set when the running handler's sentinel was destroyed before the handler returned.
    bool freedWhileRunning = false;
};

/// @brief Captured by value in a handler, tells whether the backend destroyed the handler while it ran.
///
/// Every copy of the handler holds its own sentinel; only the destruction of the copy that is running counts.
class LifeSentinel {
public:
    /// @param life Where to report; must outlive every copy.
    explicit LifeSentinel(HandlerLife& life) noexcept : _life{&life} {}

    /// @brief Reports its own destruction when it belongs to the running handler.
    ~LifeSentinel() {
        if (_life->running == this) {
            _life->freedWhileRunning = true;
        }
    }

    /// @brief A copy, for another copy of the handler.
    LifeSentinel(LifeSentinel const&) = default;
    /// @brief Copies the report target.
    /// @return This sentinel.
    LifeSentinel& operator=(LifeSentinel const&) = default;
    /// @brief A copy, for a moved handler.
    LifeSentinel(LifeSentinel&&) = default;
    /// @brief Copies the report target.
    /// @return This sentinel.
    LifeSentinel& operator=(LifeSentinel&&) = default;

    /// @brief Where it reports.
    /// @return The report.
    [[nodiscard]] HandlerLife* life() const noexcept { return _life; }

private:
    HandlerLife* _life;
};

/// @brief Case: a handler may destroy its own widget; the backend keeps the running handler alive until it returns,
///        and stays usable after.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> handlerMayDestroyItsWidget(ConformanceProbe& probe) {
    HandlerLife life;
    int clicks = 0;
    std::optional<Mounted> view;
    // After the reset the handler touches nothing it captured: its captures are gone if the backend let them go.
    view.emplace(probe.runtime(), probe.backend(),
                 ui::button({.label = "Close", .onClick = [sentinel = LifeSentinel{life}, &view, &clicks] {
                                 HandlerLife* const report = sentinel.life();
                                 std::optional<Mounted>* const own = &view;
                                 ++clicks;
                                 report->running = &sentinel;
                                 own->reset();
                                 report->running = nullptr;
                             }}));
    probe.settle();
    probe.click(view->root());
    probe.settle();
    Checks checks;
    checks.that(clicks == 1,
                "the click that destroys its own button ran the action " + std::to_string(clicks) + " times");
    checks.that(!view.has_value(), "the click did not destroy its own button");
    checks.that(!life.freedWhileRunning,
                "destroying a button from its own handler destroyed the running handler; the backend must keep it "
                "alive until it returns");
    Mounted const after{probe.runtime(), probe.backend(), ui::text({.text = "after"})};
    probe.settle();
    checks.text("a Text mounted after a handler destroyed its own widget", "after", probe.textOf(after.root()));
    checks.that(clicks == 1, "a handler ran again after it destroyed its own widget");
    return checks.result();
}

/// @brief Drags a card carrying key 7 onto a panel built with @p accepts, and returns what the panel received.
/// @param probe The backend under test.
/// @param accepts The panel's predicate; empty leaves `Common::accepts` unset.
/// @return The keys the panel's `onDrop` received.
[[nodiscard]] inline std::vector<Key> dropOntoPanel(ConformanceProbe& probe, std::function<bool(Key const&)> accepts) {
    std::vector<Key> dropped;
    Mounted const card{probe.runtime(), probe.backend(),
                       ui::text({.text = "card", .common = {.dragKey = std::optional<Key>{Key{std::int64_t{7}}}}})};
    Mounted const target{
        probe.runtime(), probe.backend(),
        ui::panel({.title = "Done",
                   .common = {.accepts = std::move(accepts),
                              .onDrop = [&dropped](Key key, DropPosition) { dropped.push_back(std::move(key)); }}})};
    probe.settle();
    probe.drag(card.root(), target.root());
    probe.settle();
    return dropped;
}

/// @brief Case: a drag onto a target that accepts the key delivers it once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dragOntoAcceptingTarget(ConformanceProbe& probe) {
    Checks checks;
    checks.that(dropOntoPanel(probe, [](Key const& key) { return key == Key{std::int64_t{7}}; }) ==
                    std::vector<Key>{Key{std::int64_t{7}}},
                "a drop the target accepts did not deliver the dragged key exactly once");
    return checks.result();
}

/// @brief Case: a drag onto a target that refuses the key delivers nothing.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dragOntoRefusingTarget(ConformanceProbe& probe) {
    Checks checks;
    checks.that(dropOntoPanel(probe, [](Key const&) { return false; }).empty(),
                "a drop the target refuses reached its onDrop");
    return checks.result();
}

/// @brief Case: a drop target without `accepts` takes every key.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dropTargetWithoutAcceptsTakesAll(ConformanceProbe& probe) {
    Checks checks;
    checks.that(dropOntoPanel(probe, {}) == std::vector<Key>{Key{std::int64_t{7}}},
                "a drop target without accepts refused a key");
    return checks.result();
}

/// @brief Case: a drop on a target that takes all three positions reports the one the pointer was released at, and a
///        target that takes `Before` and `After` only reports the half it was released in.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dropReportsItsPosition(ConformanceProbe& probe) {
    Checks checks;
    // Mounts a card and a target that takes @p taken, releases the card at each of @p releases in turn and returns
    // where each drop landed.
    auto const landings = [&probe](DropPositions taken, std::vector<DropPosition> const& releases) {
        std::vector<DropPosition> landed;
        Mounted const card{
            probe.runtime(), probe.backend(),
            ui::text({.text = "card", .common = {.dragKey = std::optional<Key>{Key{std::int64_t{7}}}}})};
        Mounted const target{
            probe.runtime(), probe.backend(),
            ui::panel(
                {.title = "Target",
                 .child = ui::text({.text = "one\ntwo\nthree\nfour"}),
                 .common = {.onDrop = [&landed](Key const&, DropPosition position) { landed.push_back(position); },
                            .dropPositions = taken}})};
        probe.settle();
        for (DropPosition const position : releases) {
            probe.dragTo(card.root(), target.root(), position);
        }
        return landed;
    };
    std::vector<DropPosition> const releases{DropPosition::Before, DropPosition::Into, DropPosition::After};
    checks.that(landings({.before = true, .after = true, .into = true}, releases) == releases,
                "a drop released at the leading edge, the middle and the trailing edge of a target that takes all "
                "three did not report before, into and after");
    checks.that(
        landings({.before = true, .after = true, .into = false}, {DropPosition::Before, DropPosition::After}) ==
            std::vector<DropPosition>{DropPosition::Before, DropPosition::After},
        "a drop on a target without into did not report the half it was released in");
    return checks.result();
}

/// @brief Case: a tree reports what its keys and its drags do, and changes nothing itself.
///
/// Four rows: `1` open with children `2` and `3`, and `4` closed with a child that is not shown. Down and Enter select
/// row 2; Left from an open row reports it closed and, from a child, only moves focus to its parent; Right on a closed
/// row reports it open; Ctrl+Down moves a row after its next sibling; and a row dragged into its own subtree reports
/// no move, while one dragged onto another reports it.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> treeReportsKeysAndMoves(ConformanceProbe& probe) {
    struct Part {
        std::int64_t id;
        std::string name;
    };
    std::vector<std::string> log;
    auto const keyText = [](Key const& key) { return std::to_string(std::get<std::int64_t>(key)); };
    Tree spec;
    spec.rows = Prop<std::vector<TreeRow>>{std::vector<TreeRow>{
        {.key = Key{std::int64_t{1}}, .depth = 0, .hasChildren = true, .expanded = true},
        {.key = Key{std::int64_t{2}}, .depth = 1, .hasChildren = false, .expanded = false},
        {.key = Key{std::int64_t{3}}, .depth = 1, .hasChildren = false, .expanded = false},
        {.key = Key{std::int64_t{4}}, .depth = 0, .hasChildren = true, .expanded = false},
    }};
    spec.onToggle = [&](Key const& key, bool open) {
        log.push_back("toggle " + keyText(key) + (open ? " open" : " closed"));
    };
    spec.onSelect = [&](Key const& key) { log.push_back("select " + keyText(key)); };
    spec.onMove = [&](Key const& key, Key const& target, DropPosition position) {
        log.push_back("move " + keyText(key) + " " + std::string{dropPositionName(position)} + " " + keyText(target));
    };
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::tree<Part>(
                           [] {
                               return std::vector<Part>{{.id = 1, .name = "one"},
                                                        {.id = 2, .name = "two"},
                                                        {.id = 3, .name = "three"},
                                                        {.id = 4, .name = "four"}};
                           },
                           [](Part const& entry) { return Key{entry.id}; },
                           [](reactive::Signal<Part> const& entry) { return ui::text({.text = entry.peek().name}); },
                           std::move(spec))};
    probe.settle();
    auto* const tree = dynamic_cast<ContainerWidget*>(&view.root());
    Checks checks;
    if (tree == nullptr || probe.childCount(*tree) != 4) {
        return "a tree did not hold one child per visible row";
    }
    probe.press(*tree, "Down");
    probe.press(*tree, "Enter");
    probe.press(*tree, "Left");
    probe.press(*tree, "Up");
    probe.press(*tree, "Left");
    checks.that(
        log == std::vector<std::string>{"select 2", "toggle 1 closed"},
        "Down, Enter, Left, Up and Left on a tree did not select row 2, move to its parent and report it closed; "
        "got " +
            std::to_string(log.size()) + " reports");
    log.clear();
    for (int step = 0; step < 3; ++step) {
        probe.press(*tree, "Down");
    }
    probe.press(*tree, "Right");
    checks.that(log == std::vector<std::string>{"toggle 4 open"}, "Right on a closed row did not report it open");
    log.clear();
    for (int step = 0; step < 3; ++step) {
        probe.press(*tree, "Up");
    }
    probe.press(*tree, "Down");
    probe.press(*tree, "Ctrl+Down");
    checks.that(log == std::vector<std::string>{"move 2 after 3"},
                "Ctrl+Down on row 2 did not report a move after its next sibling");
    log.clear();
    Widget* const one = probe.childAt(*tree, 0);
    Widget* const two = probe.childAt(*tree, 1);
    Widget* const three = probe.childAt(*tree, 2);
    Widget* const four = probe.childAt(*tree, 3);
    if (one == nullptr || two == nullptr || three == nullptr || four == nullptr) {
        return "a tree did not hold one child per visible row";
    }
    probe.drag(*one, *two);
    checks.that(log.empty(), "a row dragged onto a row of its own subtree reported a move");
    probe.drag(*three, *four);
    checks.that(log == std::vector<std::string>{"move 3 into 4"}, "a row dragged onto another did not report a move");
    return checks.result();
}

/// @brief Case: a chord goes to the innermost widget that declares it, and one only an outer widget declares reaches
///        that widget.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> innermostChordWins(ConformanceProbe& probe) {
    std::vector<std::string> pressed;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::column(
                        {.children = {ui::button(
                             {.label = "Save",
                              .common = {.keys = {{.chord = "Ctrl+S",
                                                   .onPress = [&pressed] { pressed.emplace_back("inner"); }}}}})}})},
                    .common = {.keys = {{.chord = "Ctrl+S", .onPress = [&pressed] { pressed.emplace_back("outer"); }},
                                        {.chord = "Ctrl+Q",
                                         .onPress = [&pressed] { pressed.emplace_back("outer quit"); }}}}})};
    probe.settle();
    Widget* const button = childOf(probe, childOf(probe, &view.root(), 0), 0);
    if (button == nullptr) {
        return "a Button in a Column in a Column is not shown";
    }
    probe.press(*button, "Ctrl+S");
    probe.settle();
    probe.press(*button, "Ctrl+Q");
    probe.settle();
    Checks checks;
    checks.that(pressed == std::vector<std::string>{"inner", "outer quit"},
                "Ctrl+S then Ctrl+Q with focus on the button ran " + std::to_string(pressed.size()) +
                    " handlers, not the inner Ctrl+S and the outer Ctrl+Q");
    return checks.result();
}

/// @brief Case: a chord pressed inside a container hidden two levels up runs nothing; while shown it runs once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> hiddenChordRunsNothing(ConformanceProbe& probe) {
    reactive::Signal<bool> shown{probe.runtime(), true};
    int presses = 0;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::column(
                        {.children = {ui::button(
                             {.label = "Save",
                              .common = {.keys = {{.chord = "Ctrl+S", .onPress = [&presses] { ++presses; }}}}})}})},
                    .common = {.visible = [&shown] { return shown.get(); }}})};
    probe.settle();
    Widget* const button = childOf(probe, childOf(probe, &view.root(), 0), 0);
    if (button == nullptr) {
        return "a Button in a Column in a Column is not shown";
    }
    probe.press(*button, "Ctrl+S");  // shown: the chord runs, so the probe's press is known to reach handlers
    probe.settle();
    shown.set(false);
    probe.settle();
    probe.press(*button, "Ctrl+S");
    probe.settle();
    Checks checks;
    checks.that(presses == 1, "a chord ran " + std::to_string(presses) +
                                  " times; once while shown and not again once hidden is expected");
    return checks.result();
}

/// @brief Case: Enter on a focused button that declares an Enter chord runs the chord, not the click. A chord the
///        focused widget declares comes before the widget's own handling of the key.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> ownChordBeforeOwnKey(ConformanceProbe& probe) {
    std::vector<std::string> ran;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {
                        ui::column({.children = {ui::button({.label = "Go",
                                                             .onClick = [&ran] { ran.emplace_back("click"); },
                                                             .common = {.keys = {{.chord = "Enter", .onPress = [&ran] {
                                                                                      ran.emplace_back("chord");
                                                                                  }}}}})}})}})};
    probe.settle();
    Widget* const button = childOf(probe, childOf(probe, &view.root(), 0), 0);
    if (button == nullptr) {
        return "a Button in a Column in a Column is not shown";
    }
    probe.press(*button, "Enter");
    probe.settle();
    Checks checks;
    checks.that(ran == std::vector<std::string>{"chord"}, "Enter on a button that declares an Enter chord ran " +
                                                              std::to_string(ran.size()) +
                                                              " handlers, not the chord alone");
    return checks.result();
}

/// @brief Case: Enter on a focused button inside a column that declares an Enter chord clicks the button, and the
///        column's chord does not run. A button takes Enter for itself before its ancestors' chords.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> ownKeyBeforeAncestorChord(ConformanceProbe& probe) {
    std::vector<std::string> ran;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::button({.label = "Go", .onClick = [&ran] { ran.emplace_back("click"); }})},
                    .common = {.keys = {{.chord = "Enter", .onPress = [&ran] { ran.emplace_back("chord"); }}}}})};
    probe.settle();
    Widget* const button = childOf(probe, &view.root(), 0);
    if (button == nullptr) {
        return "a Button in a Column is not shown";
    }
    probe.press(*button, "Enter");
    probe.settle();
    Checks checks;
    checks.that(ran == std::vector<std::string>{"click"},
                "Enter on a button inside a column that declares an Enter chord ran " + std::to_string(ran.size()) +
                    " handlers, not the click alone");
    return checks.result();
}

/// @brief A dialog, open, whose content column declares an Enter chord standing in for a document's `default`, and
///        holds @p field.
/// @param ran Where the chord records `default`.
/// @param field The node inside the content column.
/// @return The dialog.
[[nodiscard]] inline Node dialogWithDefault(std::vector<std::string>& ran, Node field) {
    return ui::dialog(
        {.open = true,
         .title = "Confirm",
         .child = ui::column(
             {.children = {std::move(field)},
              .common = {.keys = {{.chord = "Enter", .onPress = [&ran] { ran.emplace_back("default"); }}}}})});
}

/// @brief The widget inside the content column of the dialog `dialogWithDefault` makes.
/// @param probe The backend under test.
/// @param view The mounted dialog.
/// @return The widget, or null while it is not shown.
[[nodiscard]] inline Widget* insideDialog(ConformanceProbe& probe, Mounted const& view) {
    return childOf(probe, childOf(probe, &view.root(), 0), 0);
}

/// @brief Case: in a dialog, Enter on a single-line text input with a submit handler commits and submits it, and the
///        dialog's Enter chord does not run.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> submittingFieldTakesEnter(ConformanceProbe& probe) {
    std::vector<std::string> ran;
    Mounted const view{
        probe.runtime(), probe.backend(),
        dialogWithDefault(
            ran, ui::textInput({.onSubmit = [&ran](std::string const& text) { ran.push_back("submit " + text); },
                                .onCommit = [&ran](std::string const& text) { ran.push_back("commit " + text); }}))};
    probe.settle();
    Widget* const field = insideDialog(probe, view);
    if (field == nullptr) {
        return "a TextInput in an open Dialog's Column is not shown";
    }
    probe.type(*field, "ok");
    probe.settle();
    probe.press(*field, "Enter");
    probe.settle();
    Checks checks;
    checks.that(ran == std::vector<std::string>{"commit ok", "submit ok"},
                "Enter on a submitting field in a dialog ran " + std::to_string(ran.size()) +
                    " handlers, not its commit and its submit alone");
    return checks.result();
}

/// @brief Case: in a dialog, Enter on a single-line text input without a submit handler commits it, and the dialog's
///        Enter chord runs once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> fieldWithoutSubmitPassesEnterOn(ConformanceProbe& probe) {
    std::vector<std::string> ran;
    Mounted const view{
        probe.runtime(), probe.backend(),
        dialogWithDefault(
            ran, ui::textInput({.onCommit = [&ran](std::string const& text) { ran.push_back("commit " + text); }}))};
    probe.settle();
    Widget* const field = insideDialog(probe, view);
    if (field == nullptr) {
        return "a TextInput in an open Dialog's Column is not shown";
    }
    probe.type(*field, "ok");
    probe.settle();
    probe.press(*field, "Enter");
    probe.settle();
    Checks checks;
    checks.that(ran == std::vector<std::string>{"commit ok", "default"},
                "Enter on a field without a submit handler in a dialog ran " + std::to_string(ran.size()) +
                    " handlers, not its commit and then the dialog's chord");
    return checks.result();
}

/// @brief Case: in a dialog, Enter on a focused check box leaves it unchanged and runs the dialog's Enter chord;
///        Space toggles it and runs no chord.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> checkboxTakesSpaceNotEnter(ConformanceProbe& probe) {
    std::vector<std::string> ran;
    Mounted const view{probe.runtime(), probe.backend(),
                       dialogWithDefault(ran, ui::checkbox({.label = "Agree", .onToggle = [&ran](bool checked) {
                                                                ran.emplace_back(checked ? "checked" : "unchecked");
                                                            }}))};
    probe.settle();
    Widget* const box = insideDialog(probe, view);
    if (box == nullptr) {
        return "a Checkbox in an open Dialog's Column is not shown";
    }
    probe.press(*box, "Enter");
    probe.settle();
    probe.press(*box, "Space");
    probe.settle();
    Checks checks;
    checks.that(ran == std::vector<std::string>{"default", "checked"},
                "Enter then Space on a check box in a dialog ran " + std::to_string(ran.size()) +
                    " handlers, not the dialog's chord and then one toggle");
    return checks.result();
}

/// @brief Case: Enter on a single-line text input that declares an Enter chord itself runs the chord, and neither
///        submits nor commits through Enter.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> fieldChordBeforeSubmit(ConformanceProbe& probe) {
    std::vector<std::string> ran;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column(
            {.children = {ui::textInput(
                 {.onSubmit = [&ran](std::string const& text) { ran.push_back("submit " + text); },
                  .onCommit = [&ran](std::string const& text) { ran.push_back("commit " + text); },
                  .common = {.keys = {{.chord = "Enter", .onPress = [&ran] { ran.emplace_back("chord"); }}}}})}})};
    probe.settle();
    Widget* const field = childOf(probe, &view.root(), 0);
    if (field == nullptr) {
        return "a TextInput in a Column is not shown";
    }
    probe.type(*field, "ok");
    probe.settle();
    probe.press(*field, "Enter");
    probe.settle();
    Checks checks;
    checks.that(ran == std::vector<std::string>{"chord"}, "Enter on a field that declares an Enter chord ran " +
                                                              std::to_string(ran.size()) +
                                                              " handlers, not the chord alone");
    return checks.result();
}

/// @brief Case: the first `autofocus` widget in document order has focus once the mount completes.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> firstAutofocusWins(ConformanceProbe& probe) {
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::text({.text = "Name"}), ui::textInput({.common = {.autofocus = true}}),
                                 ui::textInput({.common = {.autofocus = true}})}})};
    probe.settle();
    Widget const* const first = childOf(probe, &view.root(), 1);
    Widget const* const second = childOf(probe, &view.root(), 2);
    if (first == nullptr || second == nullptr) {
        return "a Column does not show its three children";
    }
    Checks checks;
    checks.that(probe.hasFocus(*first), "the first autofocus input does not have focus");
    checks.that(!probe.hasFocus(*second), "the second autofocus input has focus");
    return checks.result();
}

/// @brief Case: a menu reports only an enabled entry without a submenu, and an entry enabled later can be chosen.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> onlyEnabledMenuLeavesAreChosen(ConformanceProbe& probe) {
    reactive::Signal<bool> deletable{probe.runtime(), false};
    std::vector<std::string> chosen;
    auto const choose = [&chosen](std::string name) {
        return [&chosen, name = std::move(name)] { chosen.push_back(name); };
    };
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::menu({.items = {{.label = "Recent",
                                            .onSelect = choose("Recent"),
                                            .items = {{.label = "a.txt", .onSelect = choose("a.txt")}}},
                                           {.label = "Delete", .onSelect = choose("Delete"), .enabled = [&deletable] {
                                                return deletable.get();
                                            }}}})};
    probe.settle();
    probe.chooseMenuEntry(view.root(), {0});  // opens the submenu
    probe.chooseMenuEntry(view.root(), {0, 0});
    probe.chooseMenuEntry(view.root(), {1});  // disabled
    probe.settle();
    deletable.set(true);
    probe.settle();
    probe.chooseMenuEntry(view.root(), {1});
    probe.settle();
    Checks checks;
    checks.that(chosen == std::vector<std::string>{"a.txt", "Delete"},
                "choosing a submenu, its entry, a disabled entry and then that entry enabled ran " +
                    std::to_string(chosen.size()) + " handlers, not the submenu's entry and the enabled one");
    return checks.result();
}

/// @brief Case: a button-style menu labelled `More` over `[A, separator, B, C]` shows `More`, reports the entry past
///        the separator by its path `[2]`, and never reports the separator. A backend that leaves the separator out of
///        its rows runs C and then B.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> buttonMenuSkipsSeparator(ConformanceProbe& probe) {
    std::vector<std::string> chosen;
    auto const choose = [&chosen](std::string name) {
        return [&chosen, name = std::move(name)] { chosen.push_back(name); };
    };
    Menu menu{.items = {{.label = "A", .onSelect = choose("A")},
                        {.separator = true},
                        {.label = "B", .onSelect = choose("B")},
                        {.label = "C", .onSelect = choose("C")}},
              .style = MenuStyle::Button,
              .label = std::string{"More"}};
    Mounted const view{probe.runtime(), probe.backend(), ui::menu(std::move(menu))};
    probe.settle();
    Checks checks;
    checks.text("a button-style menu's trigger", "More", probe.textOf(view.root()));
    probe.chooseMenuEntry(view.root(), {2});
    probe.settle();
    probe.chooseMenuEntry(view.root(), {1});  // the separator
    probe.settle();
    checks.that(
        chosen == std::vector<std::string>{"B"},
        "choosing [2] and then the separator [1] ran " + std::to_string(chosen.size()) + " handlers, not B's alone");
    return checks.result();
}

/// @brief Case: dismissing a removable badge, the user removing it, runs its `onRemove` once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> removableBadgeReportsRemoval(ConformanceProbe& probe) {
    int removals = 0;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::badge({.text = std::string{"Result"}, .onRemove = [&removals] { ++removals; }})};
    probe.settle();
    probe.dismiss(view.root());
    probe.settle();
    Checks checks;
    checks.that(removals == 1, "removing the badge ran onRemove " + std::to_string(removals) + " times, not once");
    return checks.result();
}

/// @brief Case: typing into a read-only input reaches no handler; once editable again, it does.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> readOnlyInputTakesNoEdit(ConformanceProbe& probe) {
    reactive::Signal<bool> readonly{probe.runtime(), true};
    std::vector<std::string> changes;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::textInput({.value = "kept",
                                      .onChange = [&changes](std::string text) { changes.push_back(std::move(text)); },
                                      .field = {.readonly = [&readonly] { return readonly.get(); }}})};
    probe.settle();
    probe.type(view.root(), "typed");
    probe.settle();
    Checks checks;
    checks.that(changes.empty(), "typing into a read-only input reached onChange");
    checks.that(probe.textOf(view.root()) == "kept",
                "a read-only input shows '" + probe.textOf(view.root()) + "' after typing, not its value 'kept'");
    readonly.set(false);
    probe.settle();
    probe.type(view.root(), "typed");
    probe.settle();
    checks.that(changes == std::vector<std::string>{"typed"},
                "typing into the input once editable again did not reach onChange once with the text");
    return checks.result();
}

/// @brief Case: dismissing a dismissible banner reaches `onDismiss` once, and the banner stays shown.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dismissedBannerStays(ConformanceProbe& probe) {
    int dismissed = 0;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::banner({.text = "Saved", .dismissible = true, .onDismiss = [&dismissed] { ++dismissed; }})};
    probe.settle();
    probe.dismiss(view.root());
    probe.settle();
    Checks checks;
    checks.that(dismissed == 1,
                "dismissing the banner ran onDismiss " + std::to_string(dismissed) + " times, not once");
    checks.that(probe.visibleOf(view.root()), "the banner hid itself; the application hides it");
    return checks.result();
}

/// @brief Case: a closed collapsible section's content takes no click and its header does; the user's opening
///        reaches `onToggle`, and once the application opens it the content takes clicks.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> closedCollapsibleKeepsItsHeader(ConformanceProbe& probe) {
    reactive::Signal<bool> open{probe.runtime(), false};
    std::vector<std::string> ran;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::collapsible(
            {.title = "Advanced",
             .open = [&open] { return open.get(); },
             .onToggle = [&open](bool wanted) { open.set(wanted); },
             .header = ui::button({.label = "Reset", .onClick = [&ran] { ran.emplace_back("header"); }}),
             .child = ui::button({.label = "Apply", .onClick = [&ran] { ran.emplace_back("content"); }})})};
    probe.settle();
    Widget* const header = childOf(probe, &view.root(), 0);
    Widget* const content = childOf(probe, &view.root(), 1);
    if (header == nullptr || content == nullptr) {
        return "a Collapsible does not show its header and its content as its two children";
    }
    probe.click(*header);
    probe.click(*content);
    probe.settle();
    probe.expand(view.root(), true);
    probe.settle();
    probe.click(*content);
    probe.settle();
    Checks checks;
    checks.that(ran == std::vector<std::string>{"header", "content"},
                "clicking the header and the content while closed, then the content once opened, ran " +
                    std::to_string(ran.size()) + " handlers, not the header's and then the content's");
    return checks.result();
}

/// @brief Case: a drop zone takes a drop of one accepted file, compared without case, and refuses a file it does
///        not accept and several files when it takes one.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dropZoneTakesWholeDrops(ConformanceProbe& probe) {
    std::vector<std::vector<std::string>> drops;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::dropZone({.accept = {".csv"}, .onDrop = [&drops](std::vector<std::string> paths) {
                                         drops.push_back(std::move(paths));
                                     }})};
    probe.settle();
    probe.dropFiles(view.root(), {"/in/RUN.CSV"});
    probe.dropFiles(view.root(), {"/in/notes.txt"});
    probe.dropFiles(view.root(), {"/in/a.csv", "/in/b.csv"});
    probe.settle();
    Checks checks;
    checks.that(drops == std::vector<std::vector<std::string>>{{"/in/RUN.CSV"}},
                "of an accepted file, a refused one and two at once, the zone took " + std::to_string(drops.size()) +
                    " drops, not the accepted file alone");
    return checks.result();
}

/// @brief Case: a chart shows the summary of the data it was last given, not the first.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> chartShowsCurrentSummary(ConformanceProbe& probe) {
    reactive::Signal<std::string> summary{probe.runtime(), std::string{"A"}};
    Mounted const view{probe.runtime(), probe.backend(), ui::chart({.data = [&summary] {
                           ChartData data;
                           data.yMax = 1.0;
                           data.xMax = 1.0;
                           data.series.push_back(
                               ChartSeries{.label = {}, .joined = true, .points = {ChartPoint{.x = 0.5, .y = 0.5}}});
                           data.summary = summary.get();
                           return data;
                       }})};
    probe.settle();
    Checks checks;
    checks.text("a chart's summary", "A", probe.textOf(view.root()));
    summary.set("B");
    probe.settle();
    checks.text("a chart's summary once the data changed", "B", probe.textOf(view.root()));
    return checks.result();
}

/// @brief Case: an unlabelled steps indicator still names its current step.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> unlabelledStepsNameTheirCurrentStep(ConformanceProbe& probe) {
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::steps({.items = std::vector<Step>{{.label = "Product", .state = StepState::Done},
                                                             {.label = "Conditions", .state = StepState::Active}},
                                  .current = std::optional<std::size_t>{1},
                                  .labelled = false})};
    probe.settle();
    Checks checks;
    checks.text("an unlabelled steps indicator", "Conditions", probe.textOf(view.root()));
    return checks.result();
}

/// @brief Reads where the layout cases' widgets are drawn, and fails a case whose probe reads no geometry.
class Geometry {
public:
    /// @brief Over @p probe.
    /// @param probe  The backend under test.
    /// @param checks The case's checks.
    Geometry(ConformanceProbe& probe, Checks& checks) : _probe{&probe}, _checks{&checks} {}

    /// @brief Where @p widget is drawn; zero, with the case failed, when the probe reads no geometry.
    /// @param widget The widget.
    /// @return Its bounds.
    [[nodiscard]] WidgetBounds of(Widget const& widget) {
        std::optional<WidgetBounds> const bounds = _probe->boundsOf(widget);
        _checks->that(bounds.has_value(), "the probe reads no bounds, so a layout case measures nothing");
        return bounds.value_or(WidgetBounds{});
    }

    /// @brief Where @p text draws its lines; zero, with the case failed, when the probe reads none.
    /// @param text The text.
    /// @return The box around its lines.
    [[nodiscard]] WidgetBounds textOf(Widget const& text) {
        std::optional<WidgetBounds> const bounds = _probe->textExtentOf(text);
        _checks->that(bounds.has_value(), "the probe reads no bounds, so a layout case measures nothing");
        return bounds.value_or(WidgetBounds{});
    }

    /// @brief Where @p widget is drawn; zero, with the case failed, when the probe found no widget there or reads
    ///        no geometry. A case measures what the probe reported, and a backend under test can report nothing.
    /// @param widget The widget, or null when the probe found none.
    /// @return Its bounds.
    [[nodiscard]] WidgetBounds of(Widget const* widget) {
        _checks->that(widget != nullptr, "the probe reports no widget where the case expects one");
        return widget == nullptr ? WidgetBounds{} : of(*widget);
    }

    /// @brief Where @p text draws its lines; zero, with the case failed, when the probe found no widget there or
    ///        reads none.
    /// @param text The text, or null when the probe found none.
    /// @return The box around its lines.
    [[nodiscard]] WidgetBounds textOf(Widget const* text) {
        _checks->that(text != nullptr, "the probe reports no widget where the case expects one");
        return text == nullptr ? WidgetBounds{} : textOf(*text);
    }

    /// @brief Checks that a length is what it should be, within one unit.
    /// @param what     What is measured, for the message.
    /// @param expected The length it should be.
    /// @param actual   The length it is.
    void near(std::string_view what, double expected, double actual) {
        _checks->that(
            actual >= expected - 1.0 && actual <= expected + 1.0,
            std::string{what} + ": expected " + std::to_string(expected) + ", got " + std::to_string(actual));
    }

private:
    ConformanceProbe* _probe;
    Checks* _checks;
};

/// @brief A text that sizes as @p layout says.
/// @param text   The text.
/// @param layout Its size request.
/// @return The node.
[[nodiscard]] inline Node sizedText(std::string text, LayoutHints layout) {
    Text made{.text = std::move(text)};
    made.common.layout = layout;
    return ui::text(std::move(made));
}

/// @brief @p inner inside a column, so it is sized as a child is: a root fills the window or screen whatever its
///        own sizing.
/// @param inner The container a case measures.
/// @return The column.
[[nodiscard]] inline Node insideColumn(Node inner) { return ui::column(Column{.children = {std::move(inner)}}); }

/// @brief @p inner inside a row, so its height is sized as a child's is.
/// @param inner The container a case measures.
/// @return The row.
[[nodiscard]] inline Node insideRow(Node inner) { return ui::row(Row{.children = {std::move(inner)}}); }

/// @brief The container a case measures, the one child of the mounted root, and its children in order.
struct Measured {
    /// @brief The measured container; null when the root holds none.
    Widget* container = nullptr;
    /// @brief Its children.
    std::vector<Widget*> children;
};

/// @brief @p widget as a container; null when the probe found no widget there or it holds no children.
/// @param widget The widget, or null.
/// @return The container, or null.
[[nodiscard]] inline ContainerWidget const* containerOf(Widget const* widget) {
    return widget == nullptr ? nullptr : asContainer(*widget);
}

/// @brief The container a case measures, inside the root `insideColumn` or `insideRow` made.
/// @param probe The backend under test.
/// @param view  The mount.
/// @return It and its children.
[[nodiscard]] inline Measured measured(ConformanceProbe& probe, Mounted const& view) {
    Measured found;
    found.container = probe.childAt(rootContainer(view), 0);
    ContainerWidget const* const inner = found.container == nullptr ? nullptr : asContainer(*found.container);
    for (std::size_t index = 0; inner != nullptr && index < probe.childCount(*inner); ++index) {
        found.children.push_back(probe.childAt(*inner, index));
    }
    return found;
}

/// @brief Case: along a row, a stretch child's share stops at its maximum and its stretch sibling takes the rest.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> maximumCapsStretchShare(ConformanceProbe& probe) {
    Row row{.children = {sizedText("a", {.width = Sizing::stretch(), .maxWidth = 20}),
                         sizedText("b", {.width = Sizing::stretch()})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds two children");
    if (children.size() == 2) {
        geometry.near("the capped stretch child's width", 20, geometry.of(children.at(0)).width);
        geometry.near("its stretch sibling's width", 40, geometry.of(children.at(1)).width);
    }
    return checks.result();
}

/// @brief Case: an end-aligned text draws its line at the end of its width, a start-aligned one at the start.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> textAlignEnd(ConformanceProbe& probe) {
    Text ended{.text = "abc", .align = TextAlign::End};
    ended.common.layout = {.width = Sizing::fixed(20)};
    Text started{.text = "abc"};
    started.common.layout = {.width = Sizing::fixed(20)};
    Mounted const view{
        probe.runtime(), probe.backend(),
        insideColumn(ui::column(Column{.children = {ui::text(std::move(ended)), ui::text(std::move(started))}}))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the column holds two texts");
    if (children.size() == 2) {
        WidgetBounds const box = geometry.of(children.at(0));
        WidgetBounds const ink = geometry.textOf(children.at(0));
        geometry.near("the end-aligned text's right edge", box.x + 20, ink.x + ink.width);
        checks.that(ink.x - box.x > 15, "the end-aligned text starts " + std::to_string(ink.x - box.x) +
                                            " units in, not near the end of its 20 units");
        WidgetBounds const startBox = geometry.of(children.at(1));
        WidgetBounds const startInk = geometry.textOf(children.at(1));
        geometry.near("the start-aligned text's left edge", startBox.x, startInk.x);
    }
    return checks.result();
}

/// @brief Case: along a row, a percent child takes that share of the row's width and its stretch sibling the rest.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> percentSharesItsRow(ConformanceProbe& probe) {
    Row row{
        .children = {sizedText("a", {.width = Sizing::percent(25)}), sizedText("b", {.width = Sizing::stretch()})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds two children");
    if (children.size() == 2) {
        geometry.near("the percent child's width", 15, geometry.of(children.at(0)).width);
        geometry.near("its stretch sibling's width", 45, geometry.of(children.at(1)).width);
    }
    return checks.result();
}

/// @brief Case: a percent child's share stops at its maximum, and its stretch sibling takes the rest.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> percentClampedByMaximum(ConformanceProbe& probe) {
    Row row{.children = {sizedText("a", {.width = Sizing::percent(25), .maxWidth = 10}),
                         sizedText("b", {.width = Sizing::stretch()})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds two children");
    if (children.size() == 2) {
        geometry.near("the capped percent child's width", 10, geometry.of(children.at(0)).width);
        geometry.near("its stretch sibling's width", 50, geometry.of(children.at(1)).width);
    }
    return checks.result();
}

/// @brief The panes of a splitter 41 units wide, which a case measures.
/// @param probe The backend under test.
/// @param panes The panes' texts and their layout hints.
/// @param sizes The splitter's sizes; empty for none.
/// @return The mount, to measure the splitter's panes in.
[[nodiscard]] inline std::unique_ptr<Mounted> mountedSplitter(
    ConformanceProbe& probe, std::vector<std::pair<std::string, LayoutHints>> const& panes, std::vector<int> sizes) {
    Splitter split{.children = {}, .orientation = Axis::Horizontal};
    for (auto const& [text, hints] : panes) {
        split.children.push_back(sizedText(text, hints));
    }
    split.sizes = Prop<std::vector<int>>{std::move(sizes)};
    split.common.layout = {.width = Sizing::fixed(41), .height = Sizing::fixed(5)};
    auto view =
        std::make_unique<Mounted>(probe.runtime(), probe.backend(), insideColumn(ui::splitter(std::move(split))));
    probe.settle();
    return view;
}

/// @brief Case: a horizontal splitter without matching sizes places each pane by its own width sizing, and matching
///        sizes place them instead.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> splitterPlacesPanesBySizing(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    auto const widthsOf = [&](Mounted const& view) {
        std::vector<Widget*> const panes = measured(probe, view).children;
        std::vector<double> widths;
        widths.reserve(panes.size());
        for (Widget const* const pane : panes) {
            widths.push_back(geometry.of(pane).width);
        }
        return widths;
    };
    auto const share = mountedSplitter(probe, {{"a", {.width = Sizing::percent(50)}}, {"b", {}}}, {});
    std::vector<double> const shares = widthsOf(*share);
    checks.that(shares.size() == 2, "the splitter holds two panes");
    if (shares.size() == 2) {
        geometry.near("a percent(50) pane of a 41-unit splitter", 20, shares.at(0));
        geometry.near("the content pane beside it", 20, shares.at(1));
    }
    auto const equal = mountedSplitter(probe, {{"a", {}}, {"b", {}}}, {});
    std::vector<double> const halves = widthsOf(*equal);
    checks.that(halves.size() == 2, "the second splitter holds two panes");
    if (halves.size() == 2) {
        geometry.near("two content panes share equally", halves.at(0), halves.at(1));
    }
    auto const given = mountedSplitter(probe, {{"a", {.width = Sizing::percent(50)}}, {"b", {}}}, {10, 30});
    std::vector<double> const placed = widthsOf(*given);
    checks.that(placed.size() == 2, "the third splitter holds two panes");
    if (placed.size() == 2) {
        geometry.near("a pane placed by matching sizes", 10, placed.at(0));
    }
    return checks.result();
}

/// @brief Case: a splitter's panes are held within their own width bounds.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> splitterHonoursPaneBounds(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    auto const view = mountedSplitter(
        probe, {{"a", {.width = Sizing::stretch(), .maxWidth = 8}}, {"b", {.width = Sizing::stretch()}}}, {});
    std::vector<Widget*> const panes = measured(probe, *view).children;
    checks.that(panes.size() == 2, "the splitter holds two panes");
    if (panes.size() == 2) {
        geometry.near("a pane capped at 8", 8, geometry.of(panes.at(0)).width);
    }
    return checks.result();
}

/// @brief Case: a column's padding insets its children from every edge.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> paddingInsetsChildren(ConformanceProbe& probe) {
    Mounted const view{
        probe.runtime(), probe.backend(),
        insideColumn(ui::column(Column{.children = {sizedText("a", {}), sizedText("b", {})}, .padding = 3}))};
    Mounted const bare{probe.runtime(), probe.backend(),
                       insideColumn(ui::column(Column{.children = {sizedText("a", {}), sizedText("b", {})}}))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const padded = measured(probe, view);
    Measured const plain = measured(probe, bare);
    checks.that(padded.children.size() == 2 && plain.children.size() == 2 && padded.container != nullptr &&
                    plain.container != nullptr,
                "both columns hold two children");
    if (padded.children.size() == 2 && plain.children.size() == 2 && padded.container != nullptr &&
        plain.container != nullptr) {
        WidgetBounds const box = geometry.of(padded.container);
        WidgetBounds const first = geometry.of(padded.children.at(0));
        WidgetBounds const bareBox = geometry.of(plain.container);
        WidgetBounds const bareFirst = geometry.of(plain.children.at(0));
        checks.that(first.x > box.x, "a padded column's child starts inside its left edge");
        checks.that(bareFirst.x == bareBox.x, "an unpadded column's child starts at its left edge");
        checks.that(bareFirst.y == bareBox.y, "an unpadded column's child starts at its top edge");
        checks.that(first.x + first.width < box.x + box.width, "a padded column's child ends inside its right edge");
        checks.that(box.height > bareBox.height, "a padded column is taller than the same column unpadded");
    }
    return checks.result();
}

/// @brief Case: a two-step padding insets a column's ends and its sides apart.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> twoStepPaddingInsetsEndsAndSidesApart(ConformanceProbe& probe) {
    Mounted const sides{probe.runtime(), probe.backend(),
                        insideColumn(ui::column(Column{.children = {sizedText("a", {})}, .padding = Padding{0, 4}}))};
    Mounted const ends{probe.runtime(), probe.backend(),
                       insideColumn(ui::column(Column{.children = {sizedText("a", {})}, .padding = Padding{4, 0}}))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const atSides = measured(probe, sides);
    Measured const atEnds = measured(probe, ends);
    bool const found = atSides.children.size() == 1 && atEnds.children.size() == 1 && atSides.container != nullptr &&
                       atEnds.container != nullptr;
    checks.that(found, "both columns hold one child");
    if (found) {
        WidgetBounds const sideBox = geometry.of(atSides.container);
        WidgetBounds const sideChild = geometry.of(atSides.children.at(0));
        WidgetBounds const endBox = geometry.of(atEnds.container);
        WidgetBounds const endChild = geometry.of(atEnds.children.at(0));
        checks.that(sideChild.y == sideBox.y, "a column padded [0, 4] starts its child at its top edge");
        checks.that(sideChild.x > sideBox.x, "a column padded [0, 4] starts its child inside its left edge");
        checks.that(endChild.x == endBox.x, "a column padded [4, 0] starts its child at its left edge");
        checks.that(endChild.y > endBox.y, "a column padded [4, 0] starts its child below its top edge");
    }
    return checks.result();
}

/// @brief Case: a bleeding child of a padded column spans the column's width while a sibling stays inset.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> bleedingChildSpansPaddedColumn(ConformanceProbe& probe) {
    Column column{.children = {sizedText("inside", {}), sizedText("bleeds", {.bleed = true})},
                  .padding = Padding{0, 4}};
    column.common.layout = {.width = Sizing::fixed(40)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const found = measured(probe, view);
    checks.that(found.container != nullptr && found.children.size() == 2, "the column holds two children");
    if (found.container != nullptr && found.children.size() == 2) {
        WidgetBounds const box = geometry.of(found.container);
        WidgetBounds const inset = geometry.of(found.children.at(0));
        WidgetBounds const bleeding = geometry.of(found.children.at(1));
        checks.that(inset.x > box.x, "the sibling stays inside the column's padding");
        geometry.near("the bleeding child's left edge, against the column's", box.x, bleeding.x);
        geometry.near("the bleeding child's width, against the column's", box.width, bleeding.width);
    }
    return checks.result();
}

/// @brief Case: a panel padded by 5 steps whose content is a holder column, the column the interpreter makes for two
///        or more nodes, lays a bleeding child from the frame's inner left edge to its inner right edge while its
///        sibling stays inside the padding.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> bleedingChildOfHeldPanelReachesFrame(ConformanceProbe& probe) {
    Column holder{.children = {sizedText("bleeds", {.bleed = true}), sizedText("inside", {})}, .holder = true};
    Panel panel{.padding = 5, .child = ui::column(std::move(holder))};
    panel.common.layout = {.width = Sizing::fixed(40)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::panel(std::move(panel)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const found = measured(probe, view);
    ContainerWidget const* const held = found.children.size() == 1 ? containerOf(found.children.at(0)) : nullptr;
    checks.that(found.container != nullptr && held != nullptr && probe.childCount(*held) == 2,
                "the panel holds a column of two children");
    if (found.container != nullptr && held != nullptr && probe.childCount(*held) == 2) {
        WidgetBounds const frame = geometry.of(found.container);
        WidgetBounds const bleeding = geometry.of(probe.childAt(*held, 0));
        WidgetBounds const inside = geometry.of(probe.childAt(*held, 1));
        // The frame's border is a cell or a pixel or two; the padding is several cells.
        checks.that(bleeding.x >= frame.x && bleeding.x - frame.x <= 1.0,
                    "the bleeding child starts at the frame's inner left edge, not past the padding: it is " +
                        std::to_string(bleeding.x - frame.x) + " in");
        checks.that(frame.width - bleeding.width <= 2.0 + 1e-6 && bleeding.width <= frame.width,
                    "the bleeding child spans the frame's inner width: " + std::to_string(bleeding.width) + " of " +
                        std::to_string(frame.width));
        checks.that(inside.x - frame.x >= 1.5,
                    "the sibling stays inside the padding: it is " + std::to_string(inside.x - frame.x) + " in");
    }
    return checks.result();
}

/// @brief Case: a tabs node with a page inset of 5 steps whose one page holds a holder column of a bleeding child and
///        a sibling lays the bleeding child from the node's left edge to its right edge while the sibling stays
///        inside the inset; with the page taller than the tabs node, so that it scrolls, it still does.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> bleedingChildOfTabPageReachesNodeEdges(ConformanceProbe& probe) {
    Checks checks;
    for (bool const scrolls : {false, true}) {
        std::vector<Node> lines;
        lines.push_back(sizedText("bleeds", {.bleed = true}));
        for (int line = 0; line < (scrolls ? 12 : 1); ++line) {
            lines.push_back(sizedText("inside " + std::to_string(line), {}));
        }
        Tabs tabs{.tabs = {{.label = "A", .node = ui::column(Column{.children = std::move(lines), .holder = true})}},
                  .inset = 5,
                  .pageInset = 5};
        tabs.common.layout = {.width = Sizing::fixed(40), .height = scrolls ? Sizing::fixed(8) : Sizing::content()};
        Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::tabs(std::move(tabs)))};
        probe.settle();
        Geometry geometry{probe, checks};
        Measured const found = measured(probe, view);
        ContainerWidget const* const page = found.children.empty() ? nullptr : containerOf(found.children.at(0));
        ContainerWidget const* const held =
            page != nullptr && probe.childCount(*page) == 1 ? containerOf(probe.childAt(*page, 0)) : nullptr;
        std::string const where = scrolls ? " (a page that scrolls)" : "";
        checks.that(found.container != nullptr && held != nullptr && probe.childCount(*held) >= 2,
                    "the tabs node holds a page with a column of children" + where);
        if (found.container != nullptr && held != nullptr && probe.childCount(*held) >= 2) {
            WidgetBounds const node = geometry.of(found.container);
            WidgetBounds const bleeding = geometry.of(probe.childAt(*held, 0));
            WidgetBounds const inside = geometry.of(probe.childAt(*held, 1));
            geometry.near("the bleeding child's left edge, against the tabs node's" + where, node.x, bleeding.x);
            geometry.near("the bleeding child's width, against the tabs node's" + where, node.width, bleeding.width);
            checks.that(inside.x - node.x >= 1.5, "the sibling stays inside the page inset" + where + ": it is " +
                                                      std::to_string(inside.x - node.x) + " in");
        }
    }
    return checks.result();
}

/// @brief Case: along a row, a content child is at least its minimum wide.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> minimumWidensContent(ConformanceProbe& probe) {
    Row row{.children = {sizedText("ab", {.minWidth = 30}), sizedText("c", {})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds two children");
    if (children.size() == 2) {
        geometry.near("a content text with minWidth 30", 30, geometry.of(children.at(0)).width);
    }
    return checks.result();
}

/// @brief Case: across a column, a stretch child stops at its maximum, at the start.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> maximumCapsAcross(ConformanceProbe& probe) {
    Column column{.children = {sizedText("card", {.width = Sizing::stretch(), .maxWidth = 44})}};
    column.common.layout = {.width = Sizing::fixed(70)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const inside = measured(probe, view);
    std::vector<Widget*> const& children = inside.children;
    checks.that(children.size() == 1, "the column holds one child");
    if (children.size() == 1) {
        WidgetBounds const outer = geometry.of(inside.container);
        geometry.near("the column's width", 70, outer.width);
        WidgetBounds const card = geometry.of(children.at(0));
        geometry.near("a stretch child with maxWidth 44 across a 70-unit column", 44, card.width);
        geometry.near("its left edge, at the column's start", outer.x, card.x);
    }
    return checks.result();
}

/// @brief Case: down a column, a stretch child's height stops at its maximum and its stretch sibling takes the
///        rest.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> maximumCapsStretchHeight(ConformanceProbe& probe) {
    Column column{.children = {sizedText("top", {.height = Sizing::stretch(), .maxHeight = 5}),
                               sizedText("rest", {.height = Sizing::stretch()})}};
    column.common.layout = {.width = Sizing::fixed(30), .height = Sizing::fixed(20)};
    Mounted const view{probe.runtime(), probe.backend(), insideRow(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the column holds two children");
    if (children.size() == 2) {
        geometry.near("the capped stretch child's height", 5, geometry.of(children.at(0)).height);
        geometry.near("its stretch sibling's height", 15, geometry.of(children.at(1)).height);
    }
    return checks.result();
}

/// @brief Case: a row 3 units tall with `align: center` places a 1-unit text a unit down.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> rowCentresAcross(ConformanceProbe& probe) {
    Row row{.children = {sizedText("x", {})}, .align = Align::Center};
    row.common.layout = {.width = Sizing::fixed(30), .height = Sizing::fixed(3)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const inside = measured(probe, view);
    checks.that(inside.children.size() == 1, "the row holds one child");
    if (inside.children.size() == 1) {
        WidgetBounds const outer = geometry.of(inside.container);
        WidgetBounds const text = geometry.of(inside.children.at(0));
        geometry.near("the text's height", 1, text.height);
        geometry.near("the text's offset down the row", 1, text.y - outer.y);
    }
    return checks.result();
}

/// @brief Case: a column with `justify: end` places its last child's end at its own end, and `between` its first
///        child at the start and its last at the end.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> columnJustifies(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    for (Justify const justify : {Justify::End, Justify::Between}) {
        Column column{.children = {sizedText("a", {}), sizedText("b", {}), sizedText("c", {})}, .justify = justify};
        column.common.layout = {.width = Sizing::fixed(20), .height = Sizing::fixed(12)};
        Mounted const view{probe.runtime(), probe.backend(), insideRow(ui::column(std::move(column)))};
        probe.settle();
        Measured const inside = measured(probe, view);
        checks.that(inside.children.size() == 3, "the column holds three children");
        if (inside.children.size() != 3) {
            continue;
        }
        WidgetBounds const outer = geometry.of(inside.container);
        WidgetBounds const first = geometry.of(inside.children.at(0));
        WidgetBounds const last = geometry.of(inside.children.at(2));
        geometry.near(justify == Justify::End ? "end: the last child's end" : "between: the last child's end",
                      outer.y + outer.height, last.y + last.height);
        if (justify == Justify::Between) {
            geometry.near("between: the first child's start", outer.y, first.y);
        } else {
            checks.that(first.y > outer.y + 1, "end: the first child is not at the column's start");
        }
    }
    return checks.result();
}

/// @brief Case: a child capped below its column's width with `alignSelf: center` has equal space either side; a
///        stretch child with `maxWidth: 44` in a 70-unit column with `align: center` is 44 wide and centred.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> cappedChildCentres(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    for (bool const own : {true, false}) {
        LayoutHints card{.width = Sizing::stretch(), .maxWidth = own ? 20 : 44};
        if (own) {
            card.alignSelf = Align::Center;
        }
        Column column{.children = {sizedText("card", card)}, .align = own ? Align::Stretch : Align::Center};
        column.common.layout = {.width = Sizing::fixed(70)};
        Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::column(std::move(column)))};
        probe.settle();
        Measured const inside = measured(probe, view);
        checks.that(inside.children.size() == 1, "the column holds one child");
        if (inside.children.size() != 1) {
            continue;
        }
        WidgetBounds const outer = geometry.of(inside.container);
        WidgetBounds const placed = geometry.of(inside.children.at(0));
        double const before = placed.x - outer.x;
        double const after = (outer.x + outer.width) - (placed.x + placed.width);
        geometry.near(own ? "alignSelf center: the capped child's width" : "align center: the card's width",
                      own ? 20 : 44, placed.width);
        geometry.near(own ? "alignSelf center: the space after it, against the space before"
                          : "align center: the space after the card, against the space before",
                      before, after);
    }
    return checks.result();
}

/// @brief The cells of a table's row, in column order.
/// @param probe The backend under test.
/// @param table The table.
/// @param row   The row's position among the table's rows.
/// @return Its cells; empty when the table has no such row.
[[nodiscard]] inline std::vector<Widget*> rowCells(ConformanceProbe& probe, Widget const& table, std::size_t row) {
    std::vector<Widget*> cells;
    ContainerWidget const* const rows = asContainer(table);
    Widget const* const found = rows == nullptr ? nullptr : probe.childAt(*rows, row);
    ContainerWidget const* const inside = found == nullptr ? nullptr : asContainer(*found);
    for (std::size_t index = 0; inside != nullptr && index < probe.childCount(*inside); ++index) {
        cells.push_back(probe.childAt(*inside, index));
    }
    return cells;
}

/// @brief Case: in a 30-unit column with `align: End`, a badge cell ends where the column's text ends: at the
///        column's right edge, less the inset a backend gives every cell.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> endColumnPlacesBadge(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(),
                                                    {{.id = 1, .label = "ok"}, {.id = 2, .label = "x"}}};
    Mounted const view{probe.runtime(), probe.backend(),
                       insideColumn(ui::table<Entry>(
                           {{.label = "State", .width = Sizing::fixed(30), .align = Align::End}},
                           [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
                           [](reactive::Signal<Entry> const& entry) {
                               // Row 1 holds a badge, row 2 a text; both are drawn at the column's end.
                               Node cell = entry.peek().id == 1
                                               ? ui::badge({.text = [&entry] { return entry.get().label; }})
                                               : ui::text({.text = [&entry] { return entry.get().label; }});
                               return std::vector<Node>{std::move(cell)};
                           }))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Widget const* const table = probe.childAt(rootContainer(view), 0);
    std::vector<Widget*> const badgeRow = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 0);
    std::vector<Widget*> const textRow = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 1);
    checks.that(badgeRow.size() == 1 && textRow.size() == 1, "the table holds two rows of one cell");
    if (badgeRow.size() == 1 && textRow.size() == 1) {
        WidgetBounds const outer = geometry.of(table);
        WidgetBounds const badge = geometry.of(badgeRow.front());
        WidgetBounds const text = geometry.of(textRow.front());
        geometry.near("the badge's right edge, against the column's text's", text.x + text.width,
                      badge.x + badge.width);
        checks.that(badge.x - outer.x > 15, "the badge is not at the end of its 30-unit column: it starts " +
                                                std::to_string(badge.x - outer.x) + " units into the table");
    }
    return checks.result();
}

/// @brief Case: a heading row's one cell spans both columns of a table: it starts where the first column's cell does
///        and ends where the second's does, within a unit. Every cell is a container, which fills its column.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> headingSpansColumns(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(),
                                                    {{.id = 0, .label = "group"}, {.id = 1, .label = "x"}}};
    auto const filled = [](std::string text) {
        return ui::column({.children = {ui::text({.text = std::move(text)})}});
    };
    Mounted const view{
        probe.runtime(), probe.backend(),
        insideColumn(ui::table<Entry>(
            {{.label = "First", .width = Sizing::fixed(10)}, {.label = "Second", .width = Sizing::fixed(20)}},
            [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
            std::function<TableRowView(reactive::Signal<Entry> const&)>{
                [filled](reactive::Signal<Entry> const& entry) {
                    if (entry.peek().id == 0) {
                        return TableRowView{.cells = {filled("group")}, .heading = true};
                    }
                    return TableRowView{.cells = {filled("a"), filled("b")}};
                }}))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Widget const* const table = probe.childAt(rootContainer(view), 0);
    std::vector<Widget*> const heading = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 0);
    std::vector<Widget*> const data = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 1);
    checks.that(heading.size() == 1 && data.size() == 2, "the table holds a heading of one cell and a row of two");
    if (heading.size() == 1 && data.size() == 2) {
        WidgetBounds const across = geometry.of(heading.front());
        WidgetBounds const first = geometry.of(data.front());
        WidgetBounds const second = geometry.of(data.back());
        geometry.near("the heading cell's left edge, against the first column's cell's", first.x, across.x);
        geometry.near("the heading cell's right edge, against the second column's cell's", second.x + second.width,
                      across.x + across.width);
    }
    return checks.result();
}

/// @brief A table of three rows of two columns whose first row's first cell spans all three rows: the first column
///        places its cells down their rows by @p valign, and every cell is a container, which fills its column.
/// @param rows      The rows' keys, one per row, in order.
/// @param valign    How the first column places its cells down their rows.
/// @param options   The table's options.
/// @return The table.
[[nodiscard]] inline Node spanTable(reactive::Signal<std::vector<Entry>> const& rows, Align valign,
                                    TableOptions options = {}) {
    auto const filled = [](std::string text) {
        return ui::column({.children = {ui::text({.text = std::move(text)})}});
    };
    return insideColumn(ui::table<Entry>(
        {{.label = "Span", .width = Sizing::fixed(10), .valign = valign},
         {.label = "Text", .width = Sizing::fixed(20)}},
        [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
        std::function<TableRowView(reactive::Signal<Entry> const&)>{[filled](reactive::Signal<Entry> const& entry) {
            TableRowView view{.cells = {filled(entry.peek().id == 1 ? "span" : ""), filled("row")}};
            if (entry.peek().id == 1) {
                view.spans = ui::Prop<std::vector<ui::RowSpan>>{std::vector<ui::RowSpan>{{.column = 0, .rows = 3}}};
            }
            return view;
        }},
        std::move(options)));
}

/// @brief Case: a table cell that spans three rows is drawn over all three: it starts at or above the first row's
///        other cell and reaches at or below the third row's, and the second row's cell in its column has no bounds.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> spanningCellCoversItsRows(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{
        probe.runtime(), {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}}};
    Mounted const view{probe.runtime(), probe.backend(), spanTable(rows, Align::Stretch)};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Widget const* const table = probe.childAt(rootContainer(view), 0);
    std::vector<Widget*> const first = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 0);
    std::vector<Widget*> const last = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 2);
    checks.that(first.size() == 2 && last.size() == 2, "the table holds a row of two cells at its first and third");
    std::vector<Widget*> const second = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 1);
    checks.that(second.size() == 2, "the table holds a row of two cells at its second");
    if (first.size() == 2 && second.size() == 2 && last.size() == 2) {
        WidgetBounds const spanning = geometry.of(first.front());
        WidgetBounds const top = geometry.of(first.back());
        WidgetBounds const bottom = geometry.of(last.back());
        WidgetBounds const covered = geometry.of(second.front());
        checks.that(covered.width <= 0 || covered.height <= 0,
                    "the covered cell has no bounds: " + std::to_string(covered.width) + " by " +
                        std::to_string(covered.height));
        checks.that(spanning.y <= top.y + 1.0, "the spanning cell starts at the first row's other cell: " +
                                                   std::to_string(spanning.y) + " against " + std::to_string(top.y));
        checks.that(spanning.y + spanning.height >= bottom.y + bottom.height - 1.0,
                    "the spanning cell reaches the third row's other cell's foot: " +
                        std::to_string(spanning.y + spanning.height) + " against " +
                        std::to_string(bottom.y + bottom.height));
    }
    return checks.result();
}

/// @brief Case: a click anywhere on a spanning cell's height selects the row that gives the span, not the covered
///        one: also on a line the cell's content does not reach. The cell is placed at the top of its block, and the
///        click lands on the third row's line, below it.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> clickOnSpanningCellSelectsItsRow(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{
        probe.runtime(), {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}}};
    std::vector<Key> reported;
    Mounted const view{probe.runtime(), probe.backend(),
                       spanTable(rows, Align::Start,
                                 {.selectionMode = SelectionMode::Single,
                                  .onSelectionChange = [&reported](std::vector<Key> keys, SelectionChange) {
                                      reported = std::move(keys);
                                  }})};
    probe.settle();
    Checks checks;
    Widget const* const table = probe.childAt(rootContainer(view), 0);
    std::vector<Widget*> const first = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 0);
    checks.that(first.size() == 2, "the table holds a row of two cells at its first");
    std::vector<Widget*> const last = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 2);
    checks.that(last.size() == 2, "the table holds a row of two cells at its third");
    // A click reaches the cell where it is drawn, so a spanning cell with no bounds is a failure of its own: skipping
    // the click would let a frontend that hides the cell pass.
    Geometry geometry{probe, checks};
    if (first.size() == 2 && last.size() == 2) {
        bool const drawn = geometry.of(first.front()).height > 0;
        checks.that(drawn, "the spanning cell has bounds to click on");
        if (drawn) {
            probe.clickAt(*first.front(), *last.back());
            probe.settle();
            checks.text("the keys reported after a click on the spanning cell's column at the third row's line", "1",
                        keyTexts(reported));
        }
    }
    return checks.result();
}

/// @brief Case: in a row where one cell is five lines tall, a one-line cell of a `valign: Start` column has its
///        top at the row's top, and one of a `valign: End` column its bottom at the row's bottom. Five lines, so a
///        centred cell is two lines from either, more than the unit a measure may be off by.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> columnPlacesCellsDownRow(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), {{.id = 1, .label = "x"}}};
    Mounted const view{probe.runtime(), probe.backend(),
                       insideColumn(ui::table<Entry>(
                           {{.label = "Tall", .width = Sizing::fixed(10)},
                            {.label = "Top", .width = Sizing::fixed(10), .valign = Align::Start},
                            {.label = "Bottom", .width = Sizing::fixed(10), .valign = Align::End}},
                           [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
                           [](reactive::Signal<Entry> const& entry) {
                               return std::vector<Node>{ui::text({.text = "one\ntwo\nthree\nfour\nfive"}),
                                                        ui::text({.text = [&entry] { return entry.get().label; }}),
                                                        ui::text({.text = [&entry] { return entry.get().label; }})};
                           }))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Widget const* const table = probe.childAt(rootContainer(view), 0);
    std::vector<Widget*> const cells = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 0);
    checks.that(cells.size() == 3, "the row holds three cells");
    if (cells.size() == 3) {
        WidgetBounds const tall = geometry.of(cells.at(0));
        WidgetBounds const top = geometry.of(cells.at(1));
        WidgetBounds const bottom = geometry.of(cells.at(2));
        checks.that(tall.height >= 4.5, "the five-line cell is " + std::to_string(tall.height) + " units tall");
        geometry.near("a valign Start cell's top, against the row's", tall.y, top.y);
        geometry.near("a valign End cell's bottom, against the row's", tall.y + tall.height, bottom.y + bottom.height);
    }
    return checks.result();
}

/// @brief Case: in a 5-unit column with `wrap: false`, a text longer than the column is as tall as a text of one
///        character: it is kept to one line, not broken across several.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> noWrapColumnKeepsCellsToOneLine(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(),
                                                    {{.id = 1, .label = "99.4 % LC"}, {.id = 2, .label = "x"}}};
    Mounted const view{probe.runtime(), probe.backend(),
                       insideColumn(ui::table<Entry>(
                           {{.label = "Assay", .width = Sizing::fixed(5), .wrap = false}},
                           [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
                           [](reactive::Signal<Entry> const& entry) {
                               return std::vector<Node>{ui::text({.text = [&entry] { return entry.get().label; }})};
                           }))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Widget const* const table = probe.childAt(rootContainer(view), 0);
    std::vector<Widget*> const longer = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 0);
    std::vector<Widget*> const shorter = table == nullptr ? std::vector<Widget*>{} : rowCells(probe, *table, 1);
    checks.that(longer.size() == 1 && shorter.size() == 1, "the table holds two rows of one cell");
    if (longer.size() == 1 && shorter.size() == 1) {
        geometry.near("the long text's height, against the short text's", geometry.of(shorter.front()).height,
                      geometry.of(longer.front()).height);
    }
    return checks.result();
}

/// @brief One report of a table's selection: the keys, sorted, and the kind of change.
struct SelectionReport {
    /// @brief The keys reported, sorted.
    std::vector<Key> keys;
    /// @brief The kind of change.
    SelectionChange change = SelectionChange::Replace;
};

/// @brief A table over @p rows whose user's selection is recorded in @p reports and shown without a binding.
/// @param rows    The rows.
/// @param mode    The selection mode.
/// @param reports Where each report goes.
/// @param common  The table's common properties.
/// @return The node.
[[nodiscard]] inline Node reportingTable(reactive::Signal<std::vector<Entry>> const& rows, SelectionMode mode,
                                         std::vector<SelectionReport>& reports, Common common = {}) {
    return entryTable(rows, {.selectionMode = mode,
                             .onSelectionChange =
                                 [&reports](std::vector<Key> keys, SelectionChange change) {
                                     std::ranges::sort(keys);
                                     reports.push_back({.keys = std::move(keys), .change = change});
                                 },
                             .common = std::move(common)});
}

/// @brief The last report as text: its keys, then `/replace` or `/extend`; `none` when there is none.
/// @param reports The reports.
/// @return The text.
[[nodiscard]] inline std::string lastReport(std::vector<SelectionReport> const& reports) {
    if (reports.empty()) {
        return "none";
    }
    return keyTexts(reports.back().keys) +
           (reports.back().change == SelectionChange::Replace ? "/replace" : "/extend");
}

/// @brief Positions as text, comma-separated.
/// @param rows The positions.
/// @return The text.
[[nodiscard]] inline std::string rowTexts(std::vector<std::size_t> const& rows) {
    std::string text;
    for (std::size_t const row : rows) {
        text += (text.empty() ? "" : ",") + std::to_string(row);
    }
    return text;
}

/// @brief Rows a, b, c and d, keyed 1 to 4.
/// @return The rows.
[[nodiscard]] inline std::vector<Entry> fourEntries() {
    return {{.id = 1, .label = "a"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}, {.id = 4, .label = "d"}};
}

/// @brief Case: in a `Multiple` table a plain click selects only its row, and a Ctrl-click adds a row and then
///        removes it, keeping the first. The click reports `Replace`, each Ctrl-click `Extend`.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> clickSelectsCtrlClickToggles(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), reportingTable(rows, SelectionMode::Multiple, reports)};
    probe.settle();
    Checks checks;
    probe.clickRow(view.root(), 2, RowClick::Toggle);
    probe.settle();
    probe.clickRow(view.root(), 0, RowClick::Only);
    probe.settle();
    checks.text("the rows selected after a Ctrl-click on c and a click on a", "0",
                rowTexts(probe.selectedRows(view.root())));
    checks.text("a click's report", "1/replace", lastReport(reports));
    probe.clickRow(view.root(), 1, RowClick::Toggle);
    probe.settle();
    checks.text("the rows selected after a Ctrl-click on b", "0,1", rowTexts(probe.selectedRows(view.root())));
    checks.text("a Ctrl-click's report", "1,2/extend", lastReport(reports));
    probe.clickRow(view.root(), 1, RowClick::Toggle);
    probe.settle();
    checks.text("the rows selected after a second Ctrl-click on b", "0", rowTexts(probe.selectedRows(view.root())));
    checks.text("the second Ctrl-click's report", "1/extend", lastReport(reports));
    return checks.result();
}

/// @brief Case: a click on row 1, then a Shift-click on row 3, selects rows 1 to 3; a Shift-click on row 0 then
///        selects rows 0 and 1, the range from the same anchor in place of the rest. Each Shift-click reports
///        `Replace`.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> shiftClickSelectsRange(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), reportingTable(rows, SelectionMode::Multiple, reports)};
    probe.settle();
    Checks checks;
    probe.clickRow(view.root(), 1, RowClick::Only);
    probe.settle();
    probe.clickRow(view.root(), 3, RowClick::Range);
    probe.settle();
    checks.text("the rows selected by a click on b and a Shift-click on d", "1,2,3",
                rowTexts(probe.selectedRows(view.root())));
    checks.text("the Shift-click's report", "2,3,4/replace", lastReport(reports));
    probe.clickRow(view.root(), 0, RowClick::Range);
    probe.settle();
    checks.text("the rows selected by a further Shift-click on a", "0,1", rowTexts(probe.selectedRows(view.root())));
    checks.text("the second Shift-click's report", "1,2/replace", lastReport(reports));
    return checks.result();
}

/// @brief A `Multiple` table over @p rows whose selection is of the view, every row but @p except, with each
///        report recorded in @p reports with its keys sorted.
/// @param rows     The rows.
/// @param reports  Where each report goes.
/// @param except   The keys the view leaves out.
/// @param windowed Whether the table is windowed from its first row on, two rows of overscan.
/// @return The node.
[[nodiscard]] inline Node viewSelectingTable(reactive::Signal<std::vector<Entry>> const& rows,
                                             std::vector<SelectionReport>& reports, std::vector<Key> except,
                                             bool windowed = false) {
    TableOptions options{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             std::ranges::sort(keys);
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }};
    options.selectionView = std::optional<std::vector<Key>>{std::move(except)};
    if (windowed) {
        options.virtualize.threshold = 1;
        options.virtualize.overscan = 2;
    }
    return entryTable(rows, std::move(options));
}

/// @brief Case: a windowed table of 200 rows whose selection is of the view, nothing left out. A Ctrl-click on
///        row 1 reports `Extend` with every other key, realized or not, so it acts on that key alone, and the view
///        stays: rows 0 and 1 are still marked.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> viewToggleActsOnItsKey(ConformanceProbe& probe) {
    constexpr std::int64_t count = 200;
    std::vector<Entry> entries;
    std::vector<Key> expected;
    for (std::int64_t id = 1; id <= count; ++id) {
        entries.push_back({.id = id, .label = "row " + std::to_string(id)});
        if (id != 2) {
            expected.emplace_back(id);
        }
    }
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), std::move(entries)};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), viewSelectingTable(rows, reports, {}, true)};
    probe.settle();
    Checks checks;
    probe.clickRow(view.root(), 1, RowClick::Toggle);
    probe.settle();
    checks.that(!reports.empty() && reports.back().change == SelectionChange::Extend,
                "a Ctrl-click on a selection of the view did not report Extend");
    checks.that(!reports.empty() && reports.back().keys == expected,
                "a Ctrl-click on a selection of the view did not report every other key, realized or not; it "
                "reported " +
                    std::to_string(reports.empty() ? 0 : reports.back().keys.size()) + " keys");
    std::vector<std::size_t> const marked = probe.selectedRows(view.root());
    checks.that(std::ranges::contains(marked, std::size_t{0}) && std::ranges::contains(marked, std::size_t{1}),
                "a Ctrl-click ended the selection of the view before the caller set it: marked " + rowTexts(marked));
    return checks.result();
}

/// @brief Case: a table of a, b, c and d whose selection is of the view, nothing left out, and a caller that has
///        not answered yet. A Ctrl-click on a reports `2,3,4/extend`; a Ctrl-click on c before any answer reports
///        `2,4/extend`, still leaving a out; c again reports `2,3,4/extend`. The marks stay the view's. Once the
///        caller sets the view (a left out), the toggles before it no longer count: a Ctrl-click on d reports
///        `2,3/extend`.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> viewTogglesBeforeAnAnswerAccumulate(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    reactive::Signal<std::optional<std::vector<Key>>> except{probe.runtime(), std::vector<Key>{}};
    std::vector<SelectionReport> reports;
    TableOptions options{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             std::ranges::sort(keys);
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }};
    options.selectionView = [&except] { return except.get(); };
    Mounted const view{probe.runtime(), probe.backend(), entryTable(rows, std::move(options))};
    probe.settle();
    Checks checks;
    probe.clickRow(view.root(), 0, RowClick::Toggle);
    probe.settle();
    checks.text("a first Ctrl-click's report on the view", "2,3,4/extend", lastReport(reports));
    probe.clickRow(view.root(), 2, RowClick::Toggle);
    probe.settle();
    checks.text("a second Ctrl-click's report before the caller answered the first", "2,4/extend",
                lastReport(reports));
    checks.text("the rows marked before the caller answered", "0,1,2,3", rowTexts(probe.selectedRows(view.root())));
    probe.clickRow(view.root(), 2, RowClick::Toggle);
    probe.settle();
    checks.text("a Ctrl-click undoing an unanswered one", "2,3,4/extend", lastReport(reports));
    except.set(std::vector<Key>{Key{std::int64_t{1}}});
    probe.settle();
    checks.text("the rows the answered view marks", "1,2,3", rowTexts(probe.selectedRows(view.root())));
    probe.clickRow(view.root(), 3, RowClick::Toggle);
    probe.settle();
    checks.text("a Ctrl-click after the caller set the view", "2,3/extend", lastReport(reports));
    return checks.result();
}

/// @brief Case: a table of a, b, c and d whose selection is of the view, d left out. A Ctrl-click on a reports
///        `2,3/extend` and keeps the view (rows 0 to 2 marked); a Shift-click on b then reports `1,2/replace` and
///        ends the view: rows 0 and 1 are marked before the caller answers.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> viewRangeEndsTheView(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), viewSelectingTable(rows, reports, {Key{std::int64_t{4}}})};
    probe.settle();
    Checks checks;
    checks.text("the rows the view marks", "0,1,2", rowTexts(probe.selectedRows(view.root())));
    probe.clickRow(view.root(), 0, RowClick::Toggle);
    probe.settle();
    checks.text("a Ctrl-click's report on the view", "2,3/extend", lastReport(reports));
    checks.text("the rows marked after the Ctrl-click", "0,1,2", rowTexts(probe.selectedRows(view.root())));
    probe.clickRow(view.root(), 1, RowClick::Range);
    probe.settle();
    checks.text("the Shift-click's report", "1,2/replace", lastReport(reports));
    checks.text("the rows marked after the Shift-click", "0,1", rowTexts(probe.selectedRows(view.root())));
    return checks.result();
}

/// @brief Case: a table of a, b, c and d whose selection is of the view, nothing left out, and no select-all
///        handler. Every row is marked, so Ctrl+A clears the selection: it reports `/extend` with no keys and ends
///        the view, no row marked. Ctrl+A again selects every row.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> viewSelectAllReadsItsMarks(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), viewSelectingTable(rows, reports, {})};
    probe.settle();
    Checks checks;
    checks.text("the rows the view marks", "0,1,2,3", rowTexts(probe.selectedRows(view.root())));
    probe.press(view.root(), "Ctrl+A");
    probe.settle();
    checks.text("Ctrl+A's report with every row marked by the view", "/extend", lastReport(reports));
    checks.text("the rows marked after Ctrl+A", "", rowTexts(probe.selectedRows(view.root())));
    probe.press(view.root(), "Ctrl+A");
    probe.settle();
    checks.text("a second Ctrl+A's report", "1,2,3,4/extend", lastReport(reports));
    checks.text("the rows marked after a second Ctrl+A", "0,1,2,3", rowTexts(probe.selectedRows(view.root())));
    return checks.result();
}

/// @brief Case: the keyboard on a focused table of text cells. Ctrl+A on a `Multiple` table selects every row, and
///        pressed again clears them, each reported as `Extend`. On a `Single` table Ctrl+A selects nothing and
///        reaches the enclosing column's chord, and after a click on row 1, Enter activates row 1.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> tableTakesItsKeys(ConformanceProbe& probe) {
    Checks checks;
    {
        reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
        std::vector<SelectionReport> reports;
        Mounted const view{probe.runtime(), probe.backend(), reportingTable(rows, SelectionMode::Multiple, reports)};
        probe.settle();
        probe.press(view.root(), "Ctrl+A");
        probe.settle();
        checks.text("the rows selected by Ctrl+A on a multiple table", "0,1,2,3",
                    rowTexts(probe.selectedRows(view.root())));
        checks.text("Ctrl+A's report", "1,2,3,4/extend", lastReport(reports));
        probe.press(view.root(), "Ctrl+A");
        probe.settle();
        checks.text("the rows selected by a second Ctrl+A", "", rowTexts(probe.selectedRows(view.root())));
        checks.text("the second Ctrl+A's report", "/extend", lastReport(reports));
    }
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<SelectionReport> reports;
    std::vector<Key> activated;
    int chords = 0;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {entryTable(
                        rows, {.selectionMode = SelectionMode::Single,
                               .onSelectionChange =
                                   [&reports](std::vector<Key> keys, SelectionChange change) {
                                       reports.push_back({.keys = std::move(keys), .change = change});
                                   },
                               .onActivate = [&activated](Key const& key) { activated.push_back(key); }})},
                    .common = {.keys = {{.chord = "Ctrl+A", .onPress = [&chords] { ++chords; }}}}})};
    probe.settle();
    Widget* const table = childOf(probe, &view.root(), 0);
    if (table == nullptr) {
        return "a Table in a Column is not shown";
    }
    probe.press(*table, "Ctrl+A");
    probe.settle();
    checks.text("the rows selected by Ctrl+A on a single table", "", rowTexts(probe.selectedRows(*table)));
    checks.that(chords == 1, "Ctrl+A on a single table ran the column's chord " + std::to_string(chords) + " times");
    probe.clickRow(*table, 1, RowClick::Only);
    probe.settle();
    probe.press(*table, "Enter");
    probe.settle();
    checks.text("the rows activated by Enter after a click on b", "2", keyTexts(activated));
    return checks.result();
}

/// @brief Case: a table of a heading row and three data rows. Ctrl+A selects the three data rows and not the
///        heading, and a click on the heading row changes nothing and reports nothing.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> headingIsNeverSelected(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{
        probe.runtime(),
        {{.id = 0, .label = "group"}, {.id = 1, .label = "a"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}}};
    std::vector<SelectionReport> reports;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::table<Entry>(
            {{.label = "Name"}}, [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
            std::function<TableRowView(reactive::Signal<Entry> const&)>{[](reactive::Signal<Entry> const& entry) {
                return TableRowView{.cells = {ui::text({.text = [&entry] { return entry.get().label; }})},
                                    .heading = entry.peek().id == 0};
            }},
            TableOptions{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             std::ranges::sort(keys);
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }})};
    probe.settle();
    Checks checks;
    probe.press(view.root(), "Ctrl+A");
    probe.settle();
    checks.text("the rows Ctrl+A selects beside a heading", "1,2,3", rowTexts(probe.selectedRows(view.root())));
    checks.text("Ctrl+A's report", "1,2,3/extend", lastReport(reports));
    std::size_t const before = reports.size();
    probe.clickRow(view.root(), 0, RowClick::Only);
    probe.settle();
    checks.text("the rows selected after a click on the heading", "1,2,3", rowTexts(probe.selectedRows(view.root())));
    checks.that(reports.size() == before, "a click on the heading row reported a selection");
    return checks.result();
}

/// @brief Case: a table of rows `a`, a heading, `b` and `c`, once with every row realized and once windowed (its
///        `Virtualization::threshold` below its row count). In each, Ctrl+A selects the three data rows, a Ctrl-click
///        on the heading changes nothing and reports nothing, and a click on `a` then a Shift-click on `c` selects
///        `a`, `b` and `c`: a range, a toggle and select-all pass over the heading.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> selectionPassesOverHeading(ConformanceProbe& probe) {
    Checks checks;
    for (bool const windowed : {false, true}) {
        std::string const where = windowed ? " of a windowed table" : "";
        reactive::Signal<std::vector<Entry>> const rows{
            probe.runtime(),
            {{.id = 1, .label = "a"}, {.id = 0, .label = "group"}, {.id = 2, .label = "b"}, {.id = 3, .label = "c"}}};
        std::vector<SelectionReport> reports;
        TableOptions options{.selectionMode = SelectionMode::Multiple,
                             .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                                 std::ranges::sort(keys);
                                 reports.push_back({.keys = std::move(keys), .change = change});
                             }};
        if (windowed) {
            options.virtualize.threshold = 1;
        }
        Mounted const view{
            probe.runtime(), probe.backend(),
            ui::table<Entry>(
                {{.label = "Name"}}, [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
                std::function<TableRowView(reactive::Signal<Entry> const&)>{[](reactive::Signal<Entry> const& entry) {
                    return TableRowView{.cells = {ui::text({.text = [&entry] { return entry.get().label; }})},
                                        .heading = entry.peek().id == 0};
                }},
                std::move(options))};
        probe.settle();
        probe.press(view.root(), "Ctrl+A");
        probe.settle();
        checks.text("the rows Ctrl+A selects" + where, "0,2,3", rowTexts(probe.selectedRows(view.root())));
        checks.text("Ctrl+A's report" + where, "1,2,3/extend", lastReport(reports));
        std::size_t const before = reports.size();
        probe.clickRow(view.root(), 1, RowClick::Toggle);
        probe.settle();
        checks.text("the rows selected after a Ctrl-click on the heading" + where, "0,2,3",
                    rowTexts(probe.selectedRows(view.root())));
        checks.that(reports.size() == before, "a Ctrl-click on the heading row reported a selection" + where);
        probe.clickRow(view.root(), 0, RowClick::Only);
        probe.settle();
        probe.clickRow(view.root(), 3, RowClick::Range);
        probe.settle();
        checks.text("the rows a Shift-click selects across the heading" + where, "0,2,3",
                    rowTexts(probe.selectedRows(view.root())));
        checks.text("the Shift-click's report" + where, "1,2,3/replace", lastReport(reports));
    }
    return checks.result();
}

/// @brief Case: a table of rows `a`, a heading, `b` and a last heading, once with every row realized and once
///        windowed. After a click on `a`, Shift+Down passes over the heading and selects `a` and `b`; Shift+Down
///        again, with only a heading below `b`, keeps `a` and `b` selected and never reports an empty selection;
///        Shift+Up passes back over the heading and selects `a` alone; a Shift-click on the heading then changes
///        nothing and reports nothing. A range never ends on a heading row.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> shiftArrowPassesOverHeading(ConformanceProbe& probe) {
    constexpr std::int64_t tailId = 9;
    Checks checks;
    for (bool const windowed : {false, true}) {
        std::string const where = windowed ? " of a windowed table" : "";
        reactive::Signal<std::vector<Entry>> const rows{probe.runtime(),
                                                        {{.id = 1, .label = "a"},
                                                         {.id = 0, .label = "group"},
                                                         {.id = 2, .label = "b"},
                                                         {.id = tailId, .label = "tail"}}};
        std::vector<SelectionReport> reports;
        TableOptions options{.selectionMode = SelectionMode::Multiple,
                             .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                                 std::ranges::sort(keys);
                                 reports.push_back({.keys = std::move(keys), .change = change});
                             }};
        if (windowed) {
            options.virtualize.threshold = 1;
        }
        Mounted const view{
            probe.runtime(), probe.backend(),
            ui::table<Entry>(
                {{.label = "Name"}}, [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
                std::function<TableRowView(reactive::Signal<Entry> const&)>{[](reactive::Signal<Entry> const& entry) {
                    std::int64_t const rowId = entry.peek().id;
                    return TableRowView{.cells = {ui::text({.text = [&entry] { return entry.get().label; }})},
                                        .heading = rowId == 0 || rowId == tailId};
                }},
                std::move(options))};
        probe.settle();
        probe.clickRow(view.root(), 0, RowClick::Only);
        probe.settle();
        probe.press(view.root(), "Shift+Down");
        probe.settle();
        checks.text("the rows Shift+Down selects across the heading" + where, "0,2",
                    rowTexts(probe.selectedRows(view.root())));
        checks.text("Shift+Down's report across the heading" + where, "1,2/replace", lastReport(reports));
        probe.press(view.root(), "Shift+Down");
        probe.settle();
        checks.text("the rows selected after Shift+Down toward only a heading" + where, "0,2",
                    rowTexts(probe.selectedRows(view.root())));
        checks.text("the last report after Shift+Down toward only a heading" + where, "1,2/replace",
                    lastReport(reports));
        probe.press(view.root(), "Shift+Up");
        probe.settle();
        checks.text("the rows Shift+Up selects back across the heading" + where, "0",
                    rowTexts(probe.selectedRows(view.root())));
        checks.text("Shift+Up's report back across the heading" + where, "1/replace", lastReport(reports));
        std::size_t const before = reports.size();
        probe.clickRow(view.root(), 1, RowClick::Range);
        probe.settle();
        checks.text("the rows selected after a Shift-click on the heading" + where, "0",
                    rowTexts(probe.selectedRows(view.root())));
        checks.that(reports.size() == before, "a Shift-click on the heading row reported a selection" + where);
    }
    return checks.result();
}

/// @brief The `TableSource` the summary-row cases mount: rows `a`, a summary row, `b` and `c`, keyed 1, 0, 2 and 3,
///        every row realized.
/// @param probe The backend under test, whose runtime the source lives in.
/// @return The source.
[[nodiscard]] inline TableSource summarySource(ConformanceProbe& probe) {
    constexpr std::int64_t summaryId = 0;
    auto const source =
        std::make_shared<ValueRowsSource>(probe.runtime(), std::vector<ValueColumn>{ValueColumn{.id = "name"}},
                                          [](Value const& row) { return Key{*row.field("id")->asInt()}; });
    ValueList records;
    for (auto const& [rowId, name] :
         {std::pair<std::int64_t, char const*>{1, "a"}, {summaryId, "total"}, {2, "b"}, {3, "c"}}) {
        ValueRecord record;
        record.emplace("id", Value{rowId});
        record.emplace("name", Value{std::string{name}});
        records.emplace_back(std::move(record));
    }
    source->assign(records);
    TableSource mounted;
    mounted.rows = std::make_shared<EngineRows>(source, ValueRowsSource::recordOf(),
                                                table::EngineOptions{.owner = &probe.runtime().owner()});
    mounted.alwaysWindowed = false;
    mounted.cellView = [](std::size_t, reactive::Signal<Value> const& row) {
        return ui::text({.text = [&row] {
            Value const* const name = row.get().field("name");
            return name != nullptr && name->asString() != nullptr ? *name->asString() : std::string{};
        }});
    };
    mounted.rowView = [](reactive::Signal<Value> const& row) {
        return TableRowLook{.summary = *row.peek().field("id")->asInt() == summaryId};
    };
    return mounted;
}

/// @brief Case: a `TableSource` table of rows `a`, a summary row, `b` and `c`, every row realized, under `Multiple`
///        selection. A click on `a` selects it; a Ctrl-click and then a click on the summary row change nothing and
///        report nothing; a Ctrl-click on `b` then adds `b`. A summary row is passive, as a heading row is. Only the
///        clicks a backend resolves itself are driven: over a source, a range and Ctrl+A go to the host as view rows
///        (`TableOptions::onSelectRange`), which `rangeOverSourceGoesToHost` checks.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> clickPassesOverSummary(ConformanceProbe& probe) {
    std::vector<SelectionReport> reports;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::table({TableColumn{.id = "name", .label = "Name"}}, summarySource(probe),
                  TableOptions{.selectionMode = SelectionMode::Multiple,
                               .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                                   std::ranges::sort(keys);
                                   reports.push_back({.keys = std::move(keys), .change = change});
                               }})};
    probe.settle();
    Checks checks;
    probe.clickRow(view.root(), 0, RowClick::Only);
    probe.settle();
    checks.text("the rows a click on a selects", "0", rowTexts(probe.selectedRows(view.root())));
    checks.text("the click's report", "1/replace", lastReport(reports));
    std::size_t const before = reports.size();
    probe.clickRow(view.root(), 1, RowClick::Toggle);
    probe.settle();
    checks.text("the rows selected after a Ctrl-click on the summary row", "0",
                rowTexts(probe.selectedRows(view.root())));
    probe.clickRow(view.root(), 1, RowClick::Only);
    probe.settle();
    checks.text("the rows selected after a click on the summary row", "0", rowTexts(probe.selectedRows(view.root())));
    checks.that(reports.size() == before, "a click or a Ctrl-click on the summary row reported a selection");
    probe.clickRow(view.root(), 2, RowClick::Toggle);
    probe.settle();
    checks.text("the rows selected after a Ctrl-click on b", "0,2", rowTexts(probe.selectedRows(view.root())));
    checks.text("the Ctrl-click's report on b", "1,2/extend", lastReport(reports));
    return checks.result();
}

/// @brief Case: the `TableSource` table of `clickPassesOverSummary` (`a`, a summary row, `b`, `c`, every row
///        realized, `Multiple`), with an `onSelectRange` that records the view rows it is given and resolves nothing.
///        Over a source the backend does not hold every row, so it resolves no range and no select-all itself: a
///        click on `a` then a Shift-click on `c` hand `0-3` as `Replace` to `onSelectRange`; a Shift-click on the
///        summary row hands nothing; Ctrl+A hands the whole view, `0-3`, as `Extend`; a Ctrl-click on `b` makes it
///        the anchor, so a Shift-click on `a` hands `2-0`. None of these changes the selection or reports one. The
///        same table mounted first with no `onSelectRange`: after a click on `a`, a Shift-click on `c` and Ctrl+A
///        select nothing and report nothing.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> rangeOverSourceGoesToHost(ConformanceProbe& probe) {
    Checks checks;
    // The table with no `onSelectRange` first: the backend still resolves nothing itself.
    {
        std::vector<SelectionReport> bareReports;
        Mounted const bare{
            probe.runtime(), probe.backend(),
            ui::table({TableColumn{.id = "name", .label = "Name"}}, summarySource(probe),
                      TableOptions{.selectionMode = SelectionMode::Multiple,
                                   .onSelectionChange = [&bareReports](std::vector<Key> keys, SelectionChange change) {
                                       std::ranges::sort(keys);
                                       bareReports.push_back({.keys = std::move(keys), .change = change});
                                   }})};
        probe.settle();
        probe.clickRow(bare.root(), 0, RowClick::Only);
        probe.settle();
        std::size_t const bareBefore = bareReports.size();
        probe.clickRow(bare.root(), 3, RowClick::Range);
        probe.settle();
        probe.press(bare.root(), "Ctrl+A");
        probe.settle();
        checks.text("the rows selected after a Shift-click and Ctrl+A with no onSelectRange", "0",
                    rowTexts(probe.selectedRows(bare.root())));
        checks.that(bareReports.size() == bareBefore,
                    "a Shift-click or Ctrl+A over a source with no onSelectRange reported a selection");
    }
    std::vector<SelectionReport> reports;
    std::vector<std::string> ranges;
    TableOptions options{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             std::ranges::sort(keys);
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }};
    options.onSelectRange = [&ranges](std::size_t anchor, std::size_t focus, SelectionChange change) {
        ranges.push_back(std::to_string(anchor) + "-" + std::to_string(focus) +
                         (change == SelectionChange::Replace ? "/replace" : "/extend"));
    };
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::table({TableColumn{.id = "name", .label = "Name"}}, summarySource(probe), std::move(options))};
    probe.settle();
    auto const handed = [&ranges] {
        std::string text;
        for (std::string const& range : ranges) {
            text += (text.empty() ? "" : ";") + range;
        }
        return text;
    };
    probe.clickRow(view.root(), 0, RowClick::Only);
    probe.settle();
    checks.text("the rows a click on a selects", "0", rowTexts(probe.selectedRows(view.root())));
    std::size_t const before = reports.size();
    probe.clickRow(view.root(), 3, RowClick::Range);
    probe.settle();
    checks.text("the range a Shift-click on c hands to onSelectRange", "0-3/replace", handed());
    probe.clickRow(view.root(), 1, RowClick::Range);
    probe.settle();
    checks.text("the ranges handed after a Shift-click on the summary row", "0-3/replace", handed());
    probe.press(view.root(), "Ctrl+A");
    probe.settle();
    checks.text("the ranges handed after Ctrl+A", "0-3/replace;0-3/extend", handed());
    checks.text("the rows selected after a Shift-click and Ctrl+A over a source", "0",
                rowTexts(probe.selectedRows(view.root())));
    checks.that(reports.size() == before, "a Shift-click or Ctrl+A over a source reported a selection itself");
    probe.clickRow(view.root(), 2, RowClick::Toggle);
    probe.settle();
    checks.text("the Ctrl-click's report on b", "1,2/extend", lastReport(reports));
    probe.clickRow(view.root(), 0, RowClick::Range);
    probe.settle();
    checks.text("the ranges handed after a Shift-click on a from the anchor b", "0-3/replace;0-3/extend;2-0/replace",
                handed());
    checks.text("the rows selected at the end", "0,2", rowTexts(probe.selectedRows(view.root())));
    return checks.result();
}

/// @brief Case: a windowed table of 500 data rows and then a heading, whose row lies far outside the realized window
///        and is never realized. Ctrl+A reports every data row in row order, realized or not, and never the heading's
///        key: select-all passes over a passive row the backend has not built. Then 500 more data rows go in front,
///        so the anchor (the first data row, clicked) lies far outside the window, and a Shift-click on the new first
///        row reports every data row from there to the anchor, in row order.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> selectAllPassesOverUnrealizedHeading(ConformanceProbe& probe) {
    constexpr std::int64_t dataRows = 500;
    constexpr std::int64_t headingId = 0;
    Checks checks;
    std::vector<Entry> entries;
    for (std::int64_t id = 1; id <= dataRows; ++id) {
        entries.push_back({.id = id, .label = "row " + std::to_string(id)});
    }
    entries.push_back({.id = headingId, .label = "group"});
    reactive::Signal<std::vector<Entry>> rows{probe.runtime(), std::move(entries)};
    std::vector<SelectionReport> reports;
    TableOptions options{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }};
    options.virtualize.threshold = 1;
    options.virtualize.overscan = 2;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::table<Entry>(
            {{.label = "Name"}}, [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
            std::function<TableRowView(reactive::Signal<Entry> const&)>{[](reactive::Signal<Entry> const& entry) {
                return TableRowView{.cells = {ui::text({.text = [&entry] { return entry.get().label; }})},
                                    .heading = entry.peek().id == headingId};
            }},
            std::move(options))};
    probe.settle();
    ContainerWidget const* const table = asContainer(view.root());
    checks.that(table != nullptr && probe.childCount(*table) < static_cast<std::size_t>(dataRows),
                "the windowed table realized every row, so its heading was built");
    probe.press(view.root(), "Ctrl+A");
    probe.settle();
    std::vector<Key> expected;
    for (std::int64_t id = 1; id <= dataRows; ++id) {
        expected.emplace_back(id);
    }
    checks.that(!reports.empty() && reports.back().keys == expected,
                "Ctrl+A did not report every data row in row order, realized or not; it reported " +
                    std::to_string(reports.empty() ? 0 : reports.back().keys.size()) + " keys");
    checks.that(reports.empty() || !std::ranges::contains(reports.back().keys, Key{headingId}),
                "Ctrl+A reported the key of a heading row that was never realized");
    // The anchor, row 1, then moves far below the window: a Shift-click on the new first row covers every data row
    // from there to the anchor, none of them realized but the first.
    probe.clickRow(view.root(), 0, RowClick::Only);
    probe.settle();
    std::vector<Entry> moved;
    std::vector<Key> range;
    for (std::int64_t id = dataRows + 1; id <= 2 * dataRows; ++id) {
        moved.push_back({.id = id, .label = "row " + std::to_string(id)});
        range.emplace_back(id);
    }
    range.emplace_back(std::int64_t{1});
    std::vector<Entry> const before = rows.peek();
    moved.insert(moved.end(), before.begin(), before.end());
    rows.set(std::move(moved));
    probe.settle();
    probe.clickRow(view.root(), 0, RowClick::Range);
    probe.settle();
    checks.that(!reports.empty() && reports.back().keys == range,
                "a Shift-click to an anchor outside the window did not report every data row between them in row "
                "order; it reported " +
                    std::to_string(reports.empty() ? 0 : reports.back().keys.size()) + " keys");
    return checks.result();
}

/// @brief A `Multiple` table over @p rows, windowed from its first row on, whose user's selection is recorded in
///        @p reports with the keys in the order reported.
/// @param rows    The rows.
/// @param reports Where each report goes.
/// @return The node.
[[nodiscard]] inline Node windowedReportingTable(reactive::Signal<std::vector<Entry>> const& rows,
                                                 std::vector<SelectionReport>& reports) {
    TableOptions options{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }};
    options.virtualize.threshold = 1;
    options.virtualize.overscan = 2;
    return ui::table<Entry>(
        {{.label = "Name"}}, [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
        [](reactive::Signal<Entry> const& entry) {
            return std::vector<Node>{ui::text({.text = [&entry] { return entry.get().label; }})};
        },
        std::move(options));
}

/// @brief Data rows keyed @p first to @p last, in that order.
/// @param first The first key.
/// @param last  The last key.
/// @return The rows.
[[nodiscard]] inline std::vector<Entry> keyedEntries(std::int64_t first, std::int64_t last) {
    std::vector<Entry> entries;
    for (std::int64_t id = first; id <= last; ++id) {
        entries.push_back({.id = id, .label = "row " + std::to_string(id)});
    }
    return entries;
}

/// @brief Case: in a windowed table of 500 rows, rows 1 and 2 are selected, then 500 rows go in front of them, so
///        their rows are released. A Ctrl-click on the new first row, and then Space on the row below it, each report
///        the released keys still selected beside the toggled one: a toggle keeps every selected key that exists,
///        realized or not.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> toggleKeepsReleasedSelection(ConformanceProbe& probe) {
    constexpr std::int64_t dataRows = 500;
    Checks checks;
    reactive::Signal<std::vector<Entry>> rows{probe.runtime(), keyedEntries(1, dataRows)};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), windowedReportingTable(rows, reports)};
    probe.settle();
    probe.clickRow(view.root(), 0, RowClick::Only);
    probe.settle();
    probe.clickRow(view.root(), 1, RowClick::Toggle);
    probe.settle();
    std::vector<Entry> moved = keyedEntries(dataRows + 1, 2 * dataRows);
    std::vector<Entry> const before = rows.peek();
    moved.insert(moved.end(), before.begin(), before.end());
    rows.set(std::move(moved));
    probe.settle();
    ContainerWidget const* const table = asContainer(view.root());
    checks.that(table != nullptr && probe.childCount(*table) < static_cast<std::size_t>(dataRows),
                "the windowed table realized every row");
    checks.text("the realized rows marked once the selected rows went out of the window", "",
                rowTexts(probe.selectedRows(view.root())));
    auto const sortedLast = [&reports] {
        if (reports.empty()) {
            return std::string{"none"};
        }
        SelectionReport last = reports.back();
        std::ranges::sort(last.keys);
        return lastReport({last});
    };
    probe.clickRow(view.root(), 0, RowClick::Toggle);
    probe.settle();
    checks.text("a Ctrl-click's report beside selected rows the window released", "1,2,501/extend", sortedLast());
    probe.press(view.root(), "Down");
    probe.press(view.root(), "Space");
    probe.settle();
    checks.text("Space's report beside selected rows the window released", "1,2,501,502/extend", sortedLast());
    return checks.result();
}

/// @brief Case: in a windowed table of 500 rows, a click on row 1 makes it the anchor and Down moves the current row
///        to row 2; then row 1 moves to the end, so its row is released. Shift+Down reports every row from row 3, the
///        new current row, to the anchor, in row order: the anchor holds by key, realized or not.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> keyboardRangeFromReleasedAnchor(ConformanceProbe& probe) {
    constexpr std::int64_t dataRows = 500;
    Checks checks;
    reactive::Signal<std::vector<Entry>> rows{probe.runtime(), keyedEntries(1, dataRows)};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), windowedReportingTable(rows, reports)};
    probe.settle();
    probe.clickRow(view.root(), 0, RowClick::Only);
    probe.settle();
    probe.press(view.root(), "Down");
    probe.settle();
    std::vector<Entry> moved = keyedEntries(2, dataRows);
    moved.push_back(rows.peek().front());
    rows.set(std::move(moved));
    probe.settle();
    checks.text("the realized rows marked once the anchor's row went out of the window", "",
                rowTexts(probe.selectedRows(view.root())));
    probe.press(view.root(), "Shift+Down");
    probe.settle();
    std::vector<Key> expected;
    for (std::int64_t id = 3; id <= dataRows; ++id) {
        expected.emplace_back(id);
    }
    expected.emplace_back(std::int64_t{1});
    std::string reported = "nothing";
    if (!reports.empty()) {
        std::vector<Key> const& keys = reports.back().keys;
        reported =
            std::to_string(keys.size()) + " keys" +
            (keys.empty() ? std::string{} : ", from " + keyTexts({keys.front()}) + " to " + keyTexts({keys.back()}));
    }
    checks.that(
        !reports.empty() && reports.back().keys == expected && reports.back().change == SelectionChange::Replace,
        "Shift+Down from an anchor the window released did not report rows 3 to 500 and then 1, as a "
        "replace; it reported " +
            reported);
    return checks.result();
}

/// @brief Case: a windowed table of five data rows (its `Virtualization::threshold` three) shrinks to two, below the
///        threshold. Ctrl+A then reports exactly the two rows left, never a key of a row that went with the window.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> selectAllAfterWindowEnds(ConformanceProbe& probe) {
    Checks checks;
    reactive::Signal<std::vector<Entry>> rows{probe.runtime(),
                                              {{.id = 1, .label = "a"},
                                               {.id = 2, .label = "b"},
                                               {.id = 3, .label = "c"},
                                               {.id = 4, .label = "d"},
                                               {.id = 5, .label = "e"}}};
    std::vector<SelectionReport> reports;
    TableOptions options{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             std::ranges::sort(keys);
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }};
    options.virtualize.threshold = 3;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::table<Entry>(
            {{.label = "Name"}}, [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
            [](reactive::Signal<Entry> const& entry) {
                return std::vector<Node>{ui::text({.text = [&entry] { return entry.get().label; }})};
            },
            std::move(options))};
    probe.settle();
    rows.set({{.id = 1, .label = "a"}, {.id = 2, .label = "b"}});
    probe.settle();
    probe.press(view.root(), "Ctrl+A");
    probe.settle();
    checks.text("Ctrl+A's report once the table fell below its threshold", "1,2/extend", lastReport(reports));
    checks.text("the rows Ctrl+A selects once the table fell below its threshold", "0,1",
                rowTexts(probe.selectedRows(view.root())));
    return checks.result();
}

/// @brief Case: a click on a sortable column's header reports its index once, a click on another column's header
///        reports nothing, and showing a sort reports nothing.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> headerClickAsksToSort(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    reactive::Signal<std::vector<TableSort>> shown{probe.runtime(), {}};
    std::vector<std::size_t> asked;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::table<Entry>(
            {{.label = "Name", .sortable = true}, {.label = "Id"}}, [&rows] { return rows.get(); },
            [](Entry const& entry) { return Key{entry.id}; },
            [](reactive::Signal<Entry> const& entry) {
                return std::vector<Node>{ui::text({.text = [&entry] { return entry.get().label; }}),
                                         ui::text({.text = [&entry] { return std::to_string(entry.get().id); }})};
            },
            TableOptions{.sort = [&shown] { return shown.get(); },
                         .onSort = [&asked](std::size_t column, HeaderClick) { asked.push_back(column); }})};
    probe.settle();
    Checks checks;
    shown.set({TableSort{.column = 0, .direction = SortDirection::Descending}});
    probe.settle();
    checks.that(asked.empty(), "showing a sort asked to sort");
    probe.clickHeader(view.root(), 0);
    probe.settle();
    checks.that(asked == std::vector<std::size_t>{0},
                "a click on the sortable header asked " + std::to_string(asked.size()) + " times");
    probe.clickHeader(view.root(), 1);
    probe.settle();
    checks.that(asked.size() == 1, "a click on a header that is not sortable asked to sort");
    return checks.result();
}

/// @brief Case: in a column of fixed height, a scroll that stretches in height above a text keeps the text at the
///        column's end, however long the scroll's content: the scroll takes the column's spare height, not its
///        content's.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchingScrollKeepsBarAtEnd(ConformanceProbe& probe) {
    std::vector<Node> lines;
    lines.reserve(40);
    for (int line = 1; line <= 40; ++line) {
        lines.push_back(sizedText("line " + std::to_string(line), {}));
    }
    Scroll scroll{.child = ui::column(Column{.children = std::move(lines)}), .axis = Axis::Vertical};
    scroll.common.layout = {.width = Sizing::stretch(), .height = Sizing::stretch()};
    Column column{.children = {ui::scroll(std::move(scroll)), sizedText("bar", {})}};
    column.common.layout = {.width = Sizing::fixed(30), .height = Sizing::fixed(20)};
    Mounted const view{probe.runtime(), probe.backend(), insideRow(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const inside = measured(probe, view);
    checks.that(inside.children.size() == 2, "the column holds a scroll and a bar");
    if (inside.children.size() == 2) {
        WidgetBounds const outer = geometry.of(inside.container);
        WidgetBounds const bar = geometry.of(inside.children.at(1));
        geometry.near("the bar's bottom, at the column's", outer.y + outer.height, bar.y + bar.height);
        checks.that(geometry.of(inside.children.at(0)).height < 20,
                    "the scroll is as tall as the column or taller, so the bar is pushed out of it");
    }
    return checks.result();
}

/// @brief Whether @p inner lies wholly inside @p outer, within half a unit, and is drawn at all.
/// @param outer The outer bounds.
/// @param inner The inner bounds.
/// @return True when it does.
[[nodiscard]] inline bool within(WidgetBounds const& outer, WidgetBounds const& inner) {
    return inner.height > 0 && inner.y >= outer.y - 0.5 && inner.y + inner.height <= outer.y + outer.height + 0.5;
}

/// @brief Case: a slot showing a one-row `ForEach`, which is how a switch case is mounted, fills the slot when that
///        `ForEach` is sized as the content it holds, a column of a stretching scroll above a bar.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> slotShowingStretchingForEachFills(ConformanceProbe& probe) {
    auto const row = [](reactive::Signal<int> const&) -> Node {
        std::vector<Node> lines;
        lines.reserve(40);
        for (int line = 1; line <= 40; ++line) {
            lines.push_back(sizedText("line " + std::to_string(line), {}));
        }
        Scroll scroll{.child = ui::column(Column{.children = std::move(lines)}), .axis = Axis::Vertical};
        scroll.common.layout = {.width = Sizing::stretch(), .height = Sizing::stretch()};
        Column held{.children = {ui::scroll(std::move(scroll)), sizedText("bar", {})}};
        held.common.layout = {.width = Sizing::content(), .height = Sizing::stretch()};
        return ui::column(std::move(held));
    };
    Common held;
    held.layout = {.width = Sizing::content(), .height = Sizing::stretch()};
    Switch shown{.selector = [] { return Key{std::int64_t{0}}; },
                 .cases = {{.key = Key{std::int64_t{0}},
                            .node = ui::forEach<int>([] { return std::vector<int>{0}; },
                                                     [](int const&) { return Key{std::int64_t{0}}; }, row,
                                                     Axis::Vertical, 0, held)}}};
    shown.common.layout = {.width = Sizing::stretch(), .height = Sizing::stretch()};
    Column column{.children = {ui::switchOf(std::move(shown))}};
    column.common.layout = {.width = Sizing::fixed(30), .height = Sizing::fixed(20)};
    Mounted const view{probe.runtime(), probe.backend(), insideRow(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const inside = measured(probe, view);
    checks.that(inside.children.size() == 1, "the column holds the switch's slot");
    if (inside.children.size() != 1 || inside.children.front() == nullptr) {
        return checks.result();
    }
    // The slot, then the one-row ForEach it shows, then the row it builds, then that row's bar.
    Widget const* current = inside.children.front();
    for (std::string_view const level : {"the slot", "the one-row ForEach"}) {
        ContainerWidget const* const container = current == nullptr ? nullptr : asContainer(*current);
        current = container != nullptr && probe.childCount(*container) == 1 ? probe.childAt(*container, 0) : nullptr;
        checks.that(current != nullptr, std::string{level} + " holds one child");
    }
    ContainerWidget const* const content = current == nullptr ? nullptr : asContainer(*current);
    if (content == nullptr || probe.childCount(*content) != 2) {
        checks.that(false, "the row is a column of a scroll and a bar");
        return checks.result();
    }
    WidgetBounds const outer = geometry.of(inside.container);
    WidgetBounds const bar = geometry.of(probe.childAt(*content, 1));
    geometry.near("the bar's bottom, at the column's", outer.y + outer.height, bar.y + bar.height);
    return checks.result();
}

/// @brief A mounted wrapping row and what it holds.
struct WrappingRow {
    /// @brief The mounted view.
    std::unique_ptr<Mounted> view;
    /// @brief The row and its children.
    Measured measured;
};

/// @brief Mounts a wrapping row of gap 1 @p width units wide.
/// @param probe    The backend under test.
/// @param width    The row's width, in units.
/// @param children The row's children.
/// @return The row.
[[nodiscard]] inline WrappingRow mountWrappingRow(ConformanceProbe& probe, int width, std::vector<Node> children) {
    Row row{.children = std::move(children), .gap = 1, .wrap = true};
    row.common.layout = {.width = Sizing::fixed(width)};
    WrappingRow made;
    // In a column, which gives a row its natural height; a row would stretch it to the window's.
    made.view = std::make_unique<Mounted>(probe.runtime(), probe.backend(),
                                          ui::column(Column{.children = {ui::row(std::move(row))}}));
    probe.settle();
    made.measured = measured(probe, *made.view);
    return made;
}

/// @brief The distance between two fixed(12) texts of a row of gap 1: the backend's own step 1.
/// @param probe The backend under test.
/// @param geometry Reads bounds.
/// @return The distance in units.
[[nodiscard]] inline double stepOneDistance(ConformanceProbe& probe, Geometry& geometry) {
    Row row{.children = {sizedText("a", {.width = Sizing::fixed(12)}), sizedText("b", {.width = Sizing::fixed(12)})},
            .gap = 1};
    row.common.layout = {.width = Sizing::fixed(40)};
    Mounted const view{probe.runtime(), probe.backend(), insideRow(ui::row(std::move(row)))};
    probe.settle();
    Measured const found = measured(probe, view);
    if (found.children.size() != 2) {
        return 1.0;
    }
    return geometry.of(found.children.at(1)).x - geometry.of(found.children.at(0)).x - 12.0;
}

/// @brief Case: a wrapping row starts a line only when its next child does not fit.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> wrappingRowStartsLineWhenOutOfRoom(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    double const step = stepOneDistance(probe, geometry);
    auto const texts = [] {
        std::vector<Node> children;
        for (char const* const label : {"one", "two", "three"}) {
            children.push_back(sizedText(label, {.width = Sizing::fixed(12)}));
        }
        return children;
    };
    {
        // Wide enough for all three on a line.
        WrappingRow const wide =
            mountWrappingRow(probe, static_cast<int>(std::ceil(36.0 + (2.0 * step))) + 1, texts());
        checks.that(wide.measured.children.size() == 3, "the wrapping row holds three texts");
        if (wide.measured.children.size() == 3) {
            double const top = geometry.of(wide.measured.children.at(0)).y;
            geometry.near("the second text's top, on the first's line", top,
                          geometry.of(wide.measured.children.at(1)).y);
            geometry.near("the third text's top, on the first's line", top,
                          geometry.of(wide.measured.children.at(2)).y);
        }
    }
    {
        // Room for two: the third starts the next line, under the first.
        WrappingRow const narrow = mountWrappingRow(probe, 30, texts());
        checks.that(narrow.measured.children.size() == 3, "the narrow wrapping row holds three texts");
        if (narrow.measured.children.size() == 3) {
            WidgetBounds const row = geometry.of(narrow.measured.container);
            WidgetBounds const first = geometry.of(narrow.measured.children.at(0));
            WidgetBounds const third = geometry.of(narrow.measured.children.at(2));
            geometry.near("the third text's left, at the row's", row.x, third.x);
            checks.that(third.y >= first.y + first.height - 0.5, "the third text is below the first line");
            geometry.near("the row's height, the two lines'", third.y + third.height - row.y, row.height);
        }
    }
    return checks.result();
}

/// @brief Case: a stretch child of a wrapping row takes its line's spare width, and its minimum, no more than its
///        natural width, is its basis.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> wrappingRowStretchTakesLineSpare(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    double const step = stepOneDistance(probe, geometry);
    auto const children = [] {
        std::vector<Node> made;
        made.push_back(sizedText("a stretch text of well over thirty characters, wider than the row",
                                 {.width = Sizing::stretch(), .minWidth = 10}));
        made.push_back(sizedText("fixed", {.width = Sizing::fixed(12)}));
        return made;
    };
    {
        WrappingRow const wide = mountWrappingRow(probe, 40, children());
        checks.that(wide.measured.children.size() == 2, "the wrapping row holds two texts");
        if (wide.measured.children.size() == 2) {
            WidgetBounds const stretch = geometry.of(wide.measured.children.at(0));
            WidgetBounds const fixed = geometry.of(wide.measured.children.at(1));
            geometry.near("the stretch text's width, the line less the fixed text and a step", 28.0 - step,
                          stretch.width);
            geometry.near("the fixed text's top, on the stretch text's line", stretch.y, fixed.y);
        }
    }
    {
        WrappingRow const narrow = mountWrappingRow(probe, 20, children());
        checks.that(narrow.measured.children.size() == 2, "the narrow wrapping row holds two texts");
        if (narrow.measured.children.size() == 2) {
            WidgetBounds const stretch = geometry.of(narrow.measured.children.at(0));
            WidgetBounds const fixed = geometry.of(narrow.measured.children.at(1));
            geometry.near("the stretch text's width, alone on its line", 20.0, stretch.width);
            checks.that(fixed.y >= stretch.y + stretch.height - 0.5, "the fixed text is on the next line");
        }
    }
    {
        // A stretch child's minimum is its basis only up to its natural width: a short one with a minimum wider than
        // itself leaves the room it would not fill to the child beside it.
        std::vector<Node> made;
        made.push_back(sizedText("ab", {.width = Sizing::stretch(), .minWidth = 20}));
        made.push_back(sizedText("fixed", {.width = Sizing::fixed(12)}));
        WrappingRow const row = mountWrappingRow(probe, 30, std::move(made));
        checks.that(row.measured.children.size() == 2, "the row of a short stretch text holds two texts");
        if (row.measured.children.size() == 2) {
            WidgetBounds const stretch = geometry.of(row.measured.children.at(0));
            WidgetBounds const fixed = geometry.of(row.measured.children.at(1));
            geometry.near("the fixed text's top, on a short stretch text's line", stretch.y, fixed.y);
        }
    }
    return checks.result();
}

/// @brief Case: a stack told it is the head bar, and then that it is not, keeps its children, their order and their
///        visibility.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> headBarKeepsItsChildren(ConformanceProbe& probe) {
    IViewBackend& backend = probe.backend();
    auto const bar = backend.createStack(nullptr, Axis::Vertical);
    auto const first = backend.createText(bar.get());
    first->setText("first");
    auto const second = backend.createText(bar.get());
    second->setText("second");
    second->setVisible(false);
    Checks checks;
    for (bool const headBar : {true, false, true}) {
        bar->setHeadBar(headBar);
        probe.settle();
        checks.that(probe.childCount(*bar) == 2, "a stack told headBar=" + std::string{headBar ? "true" : "false"} +
                                                     " holds " + std::to_string(probe.childCount(*bar)) +
                                                     " children, not 2");
        Widget const* const one = probe.childAt(*bar, 0);
        Widget const* const two = probe.childAt(*bar, 1);
        checks.that(one != nullptr && two != nullptr, "both children are reachable");
        if (one != nullptr && two != nullptr) {
            checks.text("the first child", "first", probe.textOf(*one));
            checks.text("the second child", "second", probe.textOf(*two));
            checks.that(probe.visibleOf(*one) && !probe.visibleOf(*two),
                        "the first child is shown and the second stays hidden");
        }
    }
    return checks.result();
}

/// @brief Case: a scrollable slot of fixed height shows a column of 40 lines inside its own height and brings the
///        focused last one into view; holding a column that stretches in height, the column fills it exactly.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> scrollableSlotScrolls(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    IViewBackend& backend = probe.backend();
    for (bool const stretching : {false, true}) {
        auto const root = backend.createStack(nullptr, Axis::Vertical);
        auto const slot = backend.createSlot(root.get());
        slot->setLayout({.width = Sizing::fixed(30), .height = Sizing::fixed(20)});
        slot->setScrollable(true);
        auto const column = backend.createStack(slot.get(), Axis::Vertical);
        if (stretching) {
            column->setLayout({.width = Sizing::stretch(), .height = Sizing::stretch()});
        }
        // A button first, so a backend that focuses the first focusable widget on its own focuses the top line, not
        // the last.
        auto const first = backend.createButton(column.get());
        first->setLabel("first");
        std::vector<std::unique_ptr<TextWidget>> lines;
        for (int line = 2; line < (stretching ? 3 : 40); ++line) {
            lines.push_back(backend.createText(column.get()));
            lines.back()->setText("line " + std::to_string(line));
        }
        auto const last = backend.createButton(column.get());
        last->setLabel("last");
        probe.settle();
        WidgetBounds const box = geometry.of(*slot);
        geometry.near(stretching ? "the slot's height around a stretching column" : "the slot's height", 20,
                      box.height);
        if (stretching) {
            geometry.near("a stretching column's height in the slot", 20, geometry.of(*column).height);
            geometry.near("the first line, at the slot's top", box.y, geometry.of(*first).y);
            continue;
        }
        checks.that(!within(box, geometry.of(*last)), "the 40th line lies inside a 20-unit slot before any scroll");
        last->focus();
        probe.settle();
        checks.that(within(box, geometry.of(*last)), "the focused 40th line stays outside the slot");
    }
    return checks.result();
}

/// @brief Case: a titled panel of fixed height 20 holding one text keeps the text under its header, not centred; a
///        panel holding a column that stretches in height gives the column the height left under its header.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> panelContentStartsAtTop(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    IViewBackend& backend = probe.backend();
    auto const root = backend.createStack(nullptr, Axis::Vertical);
    auto const plain = backend.createPanel(root.get());
    plain->setTitle("panel");
    plain->setLayout({.width = Sizing::fixed(30), .height = Sizing::fixed(20)});
    auto const text = backend.createText(plain.get());
    text->setText("text");
    auto const stretched = backend.createPanel(root.get());
    stretched->setTitle("panel");
    stretched->setLayout({.width = Sizing::fixed(30), .height = Sizing::fixed(20)});
    auto const column = backend.createStack(stretched.get(), Axis::Vertical);
    column->setLayout({.width = Sizing::stretch(), .height = Sizing::stretch()});
    auto const inColumn = backend.createText(column.get());
    inColumn->setText("text");
    probe.settle();
    WidgetBounds const box = geometry.of(*plain);
    geometry.near("the plain panel's height", 20, box.height);
    double const gap = geometry.of(*text).y - box.y;
    checks.that(gap <= 3.0,
                "the text sits " + std::to_string(gap) + " units below the panel's top, not under its header");
    WidgetBounds const big = geometry.of(*stretched);
    WidgetBounds const fill = geometry.of(*column);
    checks.that(big.y + big.height - (fill.y + fill.height) <= 1.5,
                "a stretching column ends " + std::to_string(big.y + big.height - (fill.y + fill.height)) +
                    " units above the panel's bottom");
    return checks.result();
}

/// @brief Case: a splitter that stretches in a column of fixed height 20 gives each pane the whole 20; a pane that is
///        a `pinned` page (a stretching scroll above a bar) keeps its bar at the pane's bottom.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> splitterPanesFillIt(ConformanceProbe& probe) {
    std::vector<Node> lines;
    lines.reserve(40);
    for (int line = 1; line <= 40; ++line) {
        lines.push_back(sizedText("line " + std::to_string(line), {}));
    }
    Scroll scroll{.child = ui::column(Column{.children = std::move(lines)}), .axis = Axis::Vertical};
    scroll.common.layout = {.width = Sizing::stretch(), .height = Sizing::stretch()};
    Column page{.children = {ui::scroll(std::move(scroll)), sizedText("bar", {})}};
    page.common.layout = {.width = Sizing::stretch(), .height = Sizing::stretch()};
    Splitter split{.children = {ui::column(Column{.children = {sizedText("first", {})}}), ui::column(std::move(page))},
                   .orientation = Axis::Horizontal};
    split.common.layout = {.width = Sizing::stretch(), .height = Sizing::stretch()};
    Column outer{.children = {ui::splitter(std::move(split))}};
    outer.common.layout = {.width = Sizing::fixed(40), .height = Sizing::fixed(20)};
    Mounted const view{probe.runtime(), probe.backend(), insideRow(ui::column(std::move(outer)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const inside = measured(probe, view);
    checks.that(inside.children.size() == 1, "the column holds the splitter");
    ContainerWidget const* const panes = inside.children.size() == 1 ? containerOf(inside.children.at(0)) : nullptr;
    checks.that(panes != nullptr && probe.childCount(*panes) == 2, "the splitter holds two panes");
    if (panes != nullptr && probe.childCount(*panes) == 2) {
        WidgetBounds const outerBox = geometry.of(inside.container);
        for (std::size_t index = 0; index < 2; ++index) {
            geometry.near("a pane's height", 20, geometry.of(probe.childAt(*panes, index)).height);
        }
        ContainerWidget const* const pinnedPane = containerOf(probe.childAt(*panes, 1));
        checks.that(pinnedPane != nullptr && probe.childCount(*pinnedPane) == 2,
                    "the second pane holds a scroll and a bar");
        if (pinnedPane != nullptr && probe.childCount(*pinnedPane) == 2) {
            WidgetBounds const bar = geometry.of(probe.childAt(*pinnedPane, 1));
            geometry.near("the bar's bottom, at the column's", outerBox.y + outerBox.height, bar.y + bar.height);
        }
    }
    return checks.result();
}

/// @brief Case: a scrollable slot of height 20 holding a column that stretches in height with `minHeight` 30 keeps
///        the column 30 tall and scrolls it, bringing the focused last button into view; with `minHeight` 10 the
///        column is exactly 20 tall. A backend that clips what it reads shows the 30 only by the scroll.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchingChildBelowMinimumScrolls(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    IViewBackend& backend = probe.backend();
    for (int const minimum : {30, 10}) {
        auto const root = backend.createStack(nullptr, Axis::Vertical);
        auto const slot = backend.createSlot(root.get());
        slot->setLayout({.width = Sizing::fixed(30), .height = Sizing::fixed(20)});
        slot->setScrollable(true);
        auto const column = backend.createStack(slot.get(), Axis::Vertical);
        column->setLayout({.width = Sizing::stretch(), .height = Sizing::stretch(), .minHeight = minimum});
        auto const first = backend.createButton(column.get());
        first->setLabel("first");
        auto const filler = backend.createText(column.get());
        filler->setText("filler");
        filler->setLayout({.height = Sizing::fixed(24)});
        auto const last = backend.createButton(column.get());
        last->setLabel("last");
        probe.settle();
        WidgetBounds const box = geometry.of(*slot);
        geometry.near("the slot's height", 20, box.height);
        if (minimum == 10) {
            geometry.near("the column's height above its minimum", 20, geometry.of(*column).height);
        }
        if (minimum == 30) {
            checks.that(!within(box, geometry.of(*last)), "the last button lies inside the slot before any scroll");
            last->focus();
            probe.settle();
            checks.that(within(box, geometry.of(*last)), "the focused last button stays outside the slot");
        }
    }
    return checks.result();
}

/// @brief Case: in a 40-unit grid with no gap, a `fixed(10)` track and a stretch track give their texts cells 10 and
///        30 units wide.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridTracksSizeColumns(ConformanceProbe& probe) {
    Grid grid{.tracks = {GridTrack{.width = Sizing::fixed(10)}, GridTrack{.width = Sizing::stretch()}}};
    grid.cells = {GridCell{.node = sizedText("a", {})}, GridCell{.node = sizedText("b", {})}};
    grid.common.layout = {.width = Sizing::fixed(40)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::grid(std::move(grid)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the grid holds two cells");
    if (children.size() == 2) {
        geometry.near("the fixed(10) track's cell width", 10, geometry.of(children.at(0)).width);
        geometry.near("the stretch track's cell width", 30, geometry.of(children.at(1)).width);
    }
    return checks.result();
}

/// @brief Case: a 60-unit grid of two columns and no tracks gives a one-character cell and a thirty-character cell
///        30 units each: the columns are equal, whatever their content.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridColumnsAreEqual(ConformanceProbe& probe) {
    Grid grid{.columns = 2};
    grid.cells = {GridCell{.node = sizedText("a", {})}, GridCell{.node = sizedText(std::string(30, 'b'), {})}};
    grid.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::grid(std::move(grid)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the grid holds two cells");
    if (children.size() == 2) {
        geometry.near("the short cell's width", 30, geometry.of(children.at(0)).width);
        geometry.near("the long cell's width", 30, geometry.of(children.at(1)).width);
    }
    return checks.result();
}

/// @brief A fixed-width grid of three one-character texts with a least column width, in a column, as mounted by
///        `mountMinColumnGrid`.
struct MinColumnGrid {
    /// @brief The mount, kept alive while the widgets are read.
    std::unique_ptr<Mounted> view;
    /// @brief The grid's three cells.
    std::vector<Widget*> cells;
    /// @brief The text after the grid; null when there is none.
    Widget* after = nullptr;
};

/// @brief What `mountMinColumnGrid` mounts.
struct MinColumnGridSpec {
    /// @brief The grid's width in units.
    int width = 0;
    /// @brief The grid's least column width in units.
    int minColumnWidth = 0;
    /// @brief The grid's gap, a spacing step.
    int gap = 0;
    /// @brief Whether a text follows the grid in the column.
    bool withAfter = false;
};

/// @brief Mounts the grid of `MinColumnGrid`.
/// @param probe The backend under test.
/// @param spec  The grid's width, least column width and gap, and whether a text follows it.
/// @return The mount and the widgets read from it.
[[nodiscard]] inline MinColumnGrid mountMinColumnGrid(ConformanceProbe& probe, MinColumnGridSpec const& spec) {
    Grid grid{.columns = 3, .gap = spec.gap, .minColumnWidth = spec.minColumnWidth};
    for (int index = 0; index < 3; ++index) {
        grid.cells.push_back(GridCell{.node = sizedText("a", {})});
    }
    grid.common.layout = {.width = Sizing::fixed(spec.width)};
    Column column{.children = {ui::grid(std::move(grid))}};
    if (spec.withAfter) {
        column.children.push_back(sizedText("z", {}));
    }
    MinColumnGrid made;
    made.view =
        std::make_unique<Mounted>(probe.runtime(), probe.backend(), insideColumn(ui::column(std::move(column))));
    probe.settle();
    Measured const found = measured(probe, *made.view);
    if (found.children.empty()) {
        return made;
    }
    if (ContainerWidget const* const cells = containerOf(found.children.at(0)); cells != nullptr) {
        for (std::size_t index = 0; index < probe.childCount(*cells); ++index) {
            made.cells.push_back(probe.childAt(*cells, index));
        }
    }
    if (spec.withAfter && found.children.size() == 2) {
        made.after = found.children.at(1);
    }
    return made;
}

/// @brief Case: a grid of three columns with a least column width of 10 units, 25 units wide, shows two columns:
///        the third cell starts the second row under the first (25 / 10 is 2).
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridColumnsFollowWidth(ConformanceProbe& probe) {
    MinColumnGrid const made = mountMinColumnGrid(probe, {.width = 25, .minColumnWidth = 10});
    Checks checks;
    Geometry geometry{probe, checks};
    checks.that(made.cells.size() == 3, "the grid holds three cells");
    if (made.cells.size() == 3) {
        WidgetBounds const first = geometry.of(made.cells.at(0));
        WidgetBounds const second = geometry.of(made.cells.at(1));
        WidgetBounds const third = geometry.of(made.cells.at(2));
        geometry.near("the third cell's left edge, under the first", first.x, third.x);
        checks.that(second.x > first.x + 1.0, "the second cell is in a column of its own");
        checks.that(third.y > first.y + 0.5, "the third cell starts the next row");
    }
    return checks.result();
}

/// @brief Case: the same grid 30 units wide keeps three columns: three times 10 is exactly 30, which must not be
///        lost to a floating-point quotient just under 3.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridKeepsColumnsWhenRoom(ConformanceProbe& probe) {
    MinColumnGrid const made = mountMinColumnGrid(probe, {.width = 30, .minColumnWidth = 10});
    Checks checks;
    Geometry geometry{probe, checks};
    checks.that(made.cells.size() == 3, "the grid holds three cells");
    if (made.cells.size() == 3) {
        WidgetBounds const first = geometry.of(made.cells.at(0));
        WidgetBounds const second = geometry.of(made.cells.at(1));
        WidgetBounds const third = geometry.of(made.cells.at(2));
        geometry.near("the third cell's top, on the first's row", first.y, third.y);
        checks.that(second.x > first.x + 1.0 && third.x > second.x + 1.0, "the cells are in three columns");
    }
    return checks.result();
}

/// @brief Case: the same grid 9 units wide, narrower than one column, shows one: the cells stand over one another.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridFallsToOneColumn(ConformanceProbe& probe) {
    MinColumnGrid const made = mountMinColumnGrid(probe, {.width = 9, .minColumnWidth = 10});
    Checks checks;
    Geometry geometry{probe, checks};
    checks.that(made.cells.size() == 3, "the grid holds three cells");
    if (made.cells.size() == 3) {
        WidgetBounds const first = geometry.of(made.cells.at(0));
        WidgetBounds const second = geometry.of(made.cells.at(1));
        WidgetBounds const third = geometry.of(made.cells.at(2));
        geometry.near("the second cell's left edge, under the first", first.x, second.x);
        geometry.near("the third cell's left edge, under the first", first.x, third.x);
        checks.that(first.y + 0.5 < second.y && second.y + 0.5 < third.y, "the rows go down in order");
    }
    return checks.result();
}

/// @brief Case: the gap counts: 31 units wide, a gap of step 2 and a least column width of 10 hold two columns
///        (n columns need n times 10 plus n - 1 gaps), where the same width without the gap would hold three. The
///        gap is a step, not units, so the case tells the two apart only while the unit is under twice the gap's
///        distance in pixels, which the distance of step 2 leaves room for in any ordinary font.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridGapCounts(ConformanceProbe& probe) {
    MinColumnGrid const made = mountMinColumnGrid(probe, {.width = 31, .minColumnWidth = 10, .gap = 2});
    Checks checks;
    Geometry geometry{probe, checks};
    checks.that(made.cells.size() == 3, "the grid holds three cells");
    if (made.cells.size() == 3) {
        WidgetBounds const first = geometry.of(made.cells.at(0));
        WidgetBounds const third = geometry.of(made.cells.at(2));
        geometry.near("the third cell's left edge, under the first (two columns)", first.x, third.x);
        checks.that(third.y > first.y + 0.5, "the third cell starts the next row");
    }
    return checks.result();
}

/// @brief Case: a grid whose columns drop grows down, and the text after it in its column sits below its last row.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridDropGrowsDown(ConformanceProbe& probe) {
    MinColumnGrid const made = mountMinColumnGrid(probe, {.width = 25, .minColumnWidth = 10, .withAfter = true});
    Checks checks;
    Geometry geometry{probe, checks};
    checks.that(made.cells.size() == 3 && made.after != nullptr, "the grid holds three cells and a text follows it");
    if (made.cells.size() == 3 && made.after != nullptr) {
        WidgetBounds const first = geometry.of(made.cells.at(0));
        WidgetBounds const last = geometry.of(made.cells.at(2));
        WidgetBounds const after = geometry.of(made.after);
        checks.that(last.y > first.y + 0.5, "the third cell starts a second row");
        checks.that(after.y + 0.5 >= last.y + last.height, "the text after the grid is below its last row");
    }
    return checks.result();
}

/// @brief Case: a content-sized grid of two columns and no tracks is as wide as its widest cell times its columns:
///        for cells of one and ten characters, twice the width the ten characters have on their own (within a unit),
///        where the sum of the columns' naturals is about once, and the second cell keeps most of its ten
///        characters.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> gridColumnsNaturalIsWidestTimesColumns(ConformanceProbe& probe) {
    Grid grid{.columns = 2};
    grid.cells = {GridCell{.node = sizedText("a", {})}, GridCell{.node = sizedText(std::string(10, 'b'), {})}};
    grid.common.layout = {.alignSelf = Align::Start};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::grid(std::move(grid)))};
    // The same ten characters on their own: how wide they are in this backend's font, which a character is a unit
    // wide of only in a monospace one.
    Mounted const alone{probe.runtime(), probe.backend(),
                        insideColumn(sizedText(std::string(10, 'b'), {.alignSelf = Align::Start}))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const found = measured(probe, view);
    Widget const* const cell = measured(probe, alone).container;
    checks.that(found.container != nullptr && found.children.size() == 2 && cell != nullptr,
                "the grid holds two cells");
    if (found.container != nullptr && found.children.size() == 2 && cell != nullptr) {
        double const width = geometry.of(found.container).width;
        double const natural = geometry.of(cell).width;
        checks.that(natural >= 8, "ten characters are " + std::to_string(natural) + " units wide on their own");
        // The columns are as wide as the widest cell, rounded up to a whole pixel at most, so the grid is two of it;
        // the sum of the columns' naturals would be about one.
        checks.that(width >= (2 * natural) - 0.5 && width <= (2 * natural) + 1,
                    "the grid is " + std::to_string(width) + " units wide, not twice its ten-character cell (" +
                        std::to_string(natural) + " units)");
        double const second = geometry.of(found.children.at(1)).width;
        checks.that(second >= 8,
                    "the second cell keeps its ten characters: it is " + std::to_string(second) + " units wide");
    }
    return checks.result();
}

/// @brief Case: a content-sized key-value with a `captionWidth` of 20 and the pair "a", "b" is 23 units wide: the
///        caption column, the two-unit gap and the value.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> keyValueCaptionWidthSetsTheValueColumn(ConformanceProbe& probe) {
    KeyValue pairs{.items = std::vector<KeyValueItem>{{.label = "a", .value = "b"}}, .captionWidth = 20};
    Column column{.children = {ui::keyValue(std::move(pairs))}, .align = Align::Start};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 1, "the column holds the key-value");
    if (children.size() == 1) {
        geometry.near("the key-value's width", 23, geometry.of(children.front()).width);
    }
    return checks.result();
}

/// @brief Case: a badge in a `fixed(12)` track with `align: Center` has as much space before it as after it, within
///        a unit.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> centredTrackCentresBadge(ConformanceProbe& probe) {
    Grid grid{.tracks = {GridTrack{.width = Sizing::fixed(12), .align = Align::Center}}};
    grid.cells = {GridCell{.node = ui::badge({.text = std::string{"ok"}})}};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::grid(std::move(grid)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const found = measured(probe, view);
    checks.that(found.container != nullptr && found.children.size() == 1, "the grid holds one cell");
    if (found.container != nullptr && found.children.size() == 1) {
        WidgetBounds const outer = geometry.of(found.container);
        WidgetBounds const badge = geometry.of(found.children.front());
        double const before = badge.x - outer.x;
        double const after = outer.x + 12 - (badge.x + badge.width);
        checks.that(badge.width < 10, "the badge fills its track: it is " + std::to_string(badge.width) +
                                          " units wide, so its track's alignment cannot place it");
        geometry.near("the space after the badge, against the space before it", before, after);
    }
    return checks.result();
}

/// @brief Case: a content-sized chart in a 60-unit column is 40 units wide and 8 tall.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> chartHasContentSize(ConformanceProbe& probe) {
    Chart made{.data = ChartData{.xMin = 0.0, .xMax = 1.0, .yMin = 0.0, .yMax = 1.0, .summary = "chart"}};
    Column column{.children = {ui::chart(std::move(made))}, .align = Align::Start};
    column.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 1, "the column holds one child");
    if (children.size() == 1) {
        WidgetBounds const bounds = geometry.of(children.at(0));
        geometry.near("a content-sized chart's width", 40, bounds.width);
        geometry.near("a content-sized chart's height", 8, bounds.height);
    }
    return checks.result();
}

/// @brief Case: a Text given spans reads as its runs' characters, joined in order: a run's markup is characters, and
///        a run's tone changes its colour and nothing it reads.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> textSpansReadAsCharacters(ConformanceProbe& probe) {
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::text({.spans = std::vector<TextSpan>{{.text = "Lot "},
                                                                {.text = "L-26-0381", .mono = true},
                                                                {.text = " <b>x</b>", .strong = true},
                                                                {.text = " 7 left", .tone = Tone::Err}}})};
    probe.settle();
    Checks checks;
    checks.text("a Text with spans", "Lot L-26-0381 <b>x</b> 7 left", probe.textOf(view.root()));
    return checks.result();
}

/// @brief Case: a text input's description is its accessible description, after its messages, and follows its
///        binding.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> fieldDescriptionFollowsErrors(ConformanceProbe& probe) {
    reactive::Signal<std::vector<std::string>> errors{probe.runtime(), std::vector<std::string>{}};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::textInput({.field = {.errors = [&errors] { return errors.get(); },
                                                .description = "Required range 2–8 °C"}})};
    probe.settle();
    Checks checks;
    auto const read = [&probe, &view] { return probe.descriptionOf(view.root()).value_or("(none read)"); };
    checks.text("the description", "Required range 2–8 °C", read());
    errors.set({"Outside 2–8 °C"});
    probe.settle();
    checks.text("the description after an error", "Outside 2–8 °C\nRequired range 2–8 °C", read());
    errors.set({});
    probe.settle();
    checks.text("the description once the error cleared", "Required range 2–8 °C", read());
    return checks.result();
}

/// @brief Case: a slider's value text is the text it shows and the first line it announces, and follows its binding
///        while the value stands still and through a move the user makes; a setter reports nothing.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> sliderShowsAndAnnouncesValueText(ConformanceProbe& probe) {
    reactive::Signal<std::int64_t> position{probe.runtime(), std::int64_t{1}};
    reactive::Signal<std::string> unit{probe.runtime(), std::string{"mL"}};
    reactive::Signal<std::vector<std::string>> errors{probe.runtime(), std::vector<std::string>{}};
    int moves = 0;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::slider({.value = [&position] { return position.get(); },
                                   .minimum = 0,
                                   .maximum = 4,
                                   .valueText =
                                       [&position, &unit] {
                                           // Position i is 0.5 + i * 0.5.
                                           std::int64_t const halves = position.get() + 1;
                                           return std::to_string(halves / 2) + (halves % 2 == 0 ? ".0 " : ".5 ") +
                                                  unit.get();
                                       },
                                   .onChange =
                                       [&position, &moves](std::int64_t value) {
                                           ++moves;
                                           position.set(value);
                                       },
                                   .field = {.errors = [&errors] { return errors.get(); }, .description = "Dose"}})};
    Checks checks;
    auto const both = [&](std::string_view when, std::string const& text, std::string const& rest) {
        probe.settle();
        checks.text(std::string{"the value text "} + std::string{when}, text, probe.textOf(view.root()));
        checks.text(std::string{"the description "} + std::string{when}, text + "\n" + rest,
                    probe.descriptionOf(view.root()).value_or("(none read)"));
    };
    both("at first", "1.0 mL", "Dose");
    position.set(2);
    both("after the value changed", "1.5 mL", "Dose");
    unit.set("cL");
    both("after the text alone changed", "1.5 cL", "Dose");
    errors.set({"Too much"});
    both("beside an error", "1.5 cL", "Too much\nDose");
    errors.set({});
    checks.that(moves == 0, "a value or a text set by the application was reported as a move");
    probe.press(view.root(), "Right");
    both("after the user moved", "2.0 cL", "Dose");
    checks.that(moves == 1, "Right on the slider reported " + std::to_string(moves) + " moves");
    return checks.result();
}

/// @brief Case: an open dialog's description is its accessible description, and follows its binding.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dialogDescriptionFollowsBinding(ConformanceProbe& probe) {
    reactive::Signal<std::string> description{probe.runtime(), std::string{"Enter your password to sign."}};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::dialog({.open = true,
                                   .title = "Sign",
                                   .description = [&description] { return description.get(); },
                                   .child = ui::text({.text = "body"})})};
    probe.settle();
    Checks checks;
    auto const read = [&probe, &view] { return probe.descriptionOf(view.root()).value_or("(none read)"); };
    checks.text("the dialog's description", "Enter your password to sign.", read());
    description.set("Signing as Approved.");
    probe.settle();
    checks.text("the dialog's description after a change", "Signing as Approved.", read());
    return checks.result();
}

/// @brief Case: a segmented select shows its marked option; Right chooses the next one and reports it once, and stops
///        at the end; Enter goes on to the enclosing column's chord.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> segmentedSelectTakesArrows(ConformanceProbe& probe) {
    std::vector<Key> chosen;
    int chords = 0;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::select(
                        {.options = std::vector<SelectOption>{{.key = Key{std::int64_t{1}}, .label = "A"},
                                                              {.key = Key{std::int64_t{2}}, .label = "B"},
                                                              {.key = Key{std::int64_t{3}}, .label = "C"}},
                         .selected = std::optional<Key>{Key{std::int64_t{2}}},
                         .onSelect = [&chosen](Key const& key) { chosen.push_back(key); },
                         .style = SelectStyle::Segmented})},
                    .common = {.keys = {{.chord = "Enter", .onPress = [&chords] { ++chords; }}}}})};
    probe.settle();
    Widget* const select = childOf(probe, &view.root(), 0);
    if (select == nullptr) {
        return "a segmented Select in a Column is not shown";
    }
    Checks checks;
    checks.text("the marked option", "B", probe.textOf(*select));
    probe.press(*select, "Right");
    probe.settle();
    checks.text("the options chosen by Right", "3", keyTexts(chosen));
    probe.press(*select, "Right");
    probe.settle();
    checks.text("the options chosen by a Right at the end", "3", keyTexts(chosen));
    probe.press(*select, "Enter");
    probe.settle();
    checks.that(chords == 1,
                "Enter on a segmented select ran the column's chord " + std::to_string(chords) + " times");
    return checks.result();
}

/// @brief Case: a list entry with content holds it, and a click on the entry or anywhere on its content runs the
///        entry's action once; inside a hidden container neither does.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> entryContentIsTheEntrys(ConformanceProbe& probe) {
    reactive::Signal<bool> shown{probe.runtime(), true};
    int clicks = 0;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column({.children = {ui::button({.label = "WS-2026-0412, 2 h",
                                             .onClick = [&clicks] { ++clicks; },
                                             .style = ButtonStyle::Item,
                                             .child = ui::column({.children = {ui::text({.text = "WS-2026-0412"}),
                                                                               ui::text({.text = "Assay"})}}),
                                             .selected = true})},
                    .common = {.visible = [&shown] { return shown.get(); }}})};
    probe.settle();
    auto* const item = dynamic_cast<ButtonWidget*>(childOf(probe, &view.root(), 0));
    if (item == nullptr) {
        return "an item button in a Column is not shown";
    }
    Checks checks;
    ContainerWidget const& content = item->content();
    checks.that(probe.childCount(content) == 1, "the entry's content holds one column");
    auto* const column = dynamic_cast<ContainerWidget*>(probe.childAt(content, 0));
    Widget* const first = column != nullptr ? probe.childAt(*column, 0) : nullptr;
    if (first == nullptr) {
        return "the entry's content shows no text";
    }
    checks.text("the content's first text", "WS-2026-0412", probe.textOf(*first));
    probe.click(*item);
    probe.settle();
    checks.that(clicks == 1, "a click on the entry ran its action " + std::to_string(clicks) + " times");
    probe.click(*first);
    probe.settle();
    checks.that(clicks == 2, "a click on its content ran the entry's action " + std::to_string(clicks - 1) + " times");
    shown.set(false);
    probe.settle();
    probe.click(*item);
    probe.click(*first);
    probe.settle();
    checks.that(clicks == 2, "a hidden entry took a click");
    return checks.result();
}

/// @brief Case: an open dialog drawn as a sheet fills the surface: a stretching text inside it is as wide as a
///        stretching text beside it, less the sheet's own padding, where a centred dialog would be its content's
///        width.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> sheetFillsSurface(ConformanceProbe& probe) {
    // What a sheet's border and padding may take off its width, in units; far less than the root is wide.
    static constexpr double kSheetPadding = 10;
    Column column{.children = {sizedText("beside", {.width = Sizing::stretch()}),
                               ui::dialog({.open = true,
                                           .title = "Sign",
                                           .child = sizedText("inside", {.width = Sizing::stretch()}),
                                           .onDismiss = {},
                                           .common = {},
                                           .sheet = true})}};
    column.common.layout = {.width = Sizing::stretch()};
    Mounted const view{probe.runtime(), probe.backend(), ui::column(std::move(column))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    ContainerWidget const& root = rootContainer(view);
    Widget const* const beside = probe.childCount(root) == 2 ? probe.childAt(root, 0) : nullptr;
    Widget const* const sheet = probe.childCount(root) == 2 ? probe.childAt(root, 1) : nullptr;
    ContainerWidget const* const overlay = sheet == nullptr ? nullptr : asContainer(*sheet);
    Widget const* const inside =
        overlay != nullptr && probe.childCount(*overlay) > 0 ? probe.childAt(*overlay, 0) : nullptr;
    checks.that(beside != nullptr && inside != nullptr, "the root holds a text, and the open sheet holds one");
    if (beside != nullptr && inside != nullptr) {
        double const full = geometry.of(beside).width;
        double const within = geometry.of(inside).width;
        checks.that(within >= full - kSheetPadding, "a sheet's stretching text is " + std::to_string(within) +
                                                        " wide, beside a root " + std::to_string(full) + " wide");
    }
    return checks.result();
}

/// @brief Case: a small push button is narrower than a normal one with the same label.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> smallButtonIsNarrower(ConformanceProbe& probe) {
    Row row{.children = {ui::button(Button{.label = "STD1", .size = ButtonSize::Small}),
                         ui::button(Button{.label = "STD1"})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds two buttons");
    if (children.size() == 2) {
        double const small = geometry.of(children.at(0)).width;
        double const normal = geometry.of(children.at(1)).width;
        checks.that(small > 0 && small < normal, "a small button is " + std::to_string(small) +
                                                     " wide, beside a normal one " + std::to_string(normal) + " wide");
    }
    return checks.result();
}

/// @brief Case: a square push button is narrower than a normal one with the same label.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> squareButtonIsNarrower(ConformanceProbe& probe) {
    Row row{.children = {ui::button(Button{.label = "\xE2\x80\xB9", .shape = ControlShape::Square}),
                         ui::button(Button{.label = "\xE2\x80\xB9"})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds two buttons");
    if (children.size() == 2) {
        double const square = geometry.of(children.at(0)).width;
        double const normal = geometry.of(children.at(1)).width;
        checks.that(square > 0 && square < normal, "a square button is " + std::to_string(square) +
                                                       " wide, beside a normal one " + std::to_string(normal) +
                                                       " wide");
    }
    return checks.result();
}

/// @brief A row of a badge sized by @p sizing and a text after it, for the badge cases.
/// @param sizing The badge's width.
/// @return The row.
[[nodiscard]] inline Node badgeThenText(Sizing sizing) {
    Badge badge{.text = std::string{"Out of spec"}};
    badge.common.layout = {.width = sizing};
    Row row{.children = {ui::badge(std::move(badge)), sizedText("next", {})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    return ui::row(std::move(row));
}

/// @brief Checks that a badge sized by @p sizing is as wide as the same badge sized by its content, and that the
///        text after it starts past it.
/// @param probe  The backend under test.
/// @param sizing The badge's width in the narrow row.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> badgeRaisedTo(ConformanceProbe& probe, Sizing sizing) {
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::column(Column{.children = {badgeThenText(sizing), badgeThenText(Sizing::content())}})};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Widget const* const narrowWidget = probe.childAt(rootContainer(view), 0);
    Widget const* const naturalWidget = probe.childAt(rootContainer(view), 1);
    ContainerWidget const* const narrow = narrowWidget == nullptr ? nullptr : asContainer(*narrowWidget);
    ContainerWidget const* const natural = naturalWidget == nullptr ? nullptr : asContainer(*naturalWidget);
    checks.that(
        narrow != nullptr && natural != nullptr && probe.childCount(*narrow) == 2 && probe.childCount(*natural) == 2,
        "the column holds two rows of a badge and a text");
    if (narrow != nullptr && natural != nullptr && probe.childCount(*narrow) == 2 && probe.childCount(*natural) == 2) {
        WidgetBounds const badge = geometry.of(probe.childAt(*narrow, 0));
        WidgetBounds const reference = geometry.of(probe.childAt(*natural, 0));
        WidgetBounds const after = geometry.of(probe.childAt(*narrow, 1));
        geometry.near("the sized badge's width, against its content width", reference.width, badge.width);
        checks.that(after.x >= badge.x + badge.width - 1.0,
                    "the text after the badge starts at " + std::to_string(after.x) +
                        ", inside the badge, which ends at " + std::to_string(badge.x + badge.width));
    }
    return checks.result();
}

/// @brief Case: a badge given a fixed width narrower than its label is raised to its natural width.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> fixedBadgeRaisedToItsNaturalWidth(ConformanceProbe& probe) {
    return badgeRaisedTo(probe, Sizing::fixed(5));
}

/// @brief Case: a badge given a percent width narrower than its label is raised to its natural width.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> percentBadgeRaisedToItsNaturalWidth(ConformanceProbe& probe) {
    return badgeRaisedTo(probe, Sizing::percent(5));
}

/// @brief A row of two stretch texts laid out in a `fixed(60)` row: the first "a", the second thirty characters in
///        words, weighted @p firstWeight and @p secondWeight; checks their widths.
/// @param probe        The backend under test.
/// @param firstWeight  The first text's stretch weight.
/// @param secondWeight The second text's stretch weight.
/// @param first        The width the first text should have, in units.
/// @param second       The width the second text should have, in units.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchPairWidths(ConformanceProbe& probe, int firstWeight,
                                                                  int secondWeight, double first, double second) {
    Row row{.children = {sizedText("a", {.width = Sizing::stretch(firstWeight)}),
                         sizedText("aaaa aaaa aaaa aaaa aaaa aaaa", {.width = Sizing::stretch(secondWeight)})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds two children");
    if (children.size() == 2) {
        geometry.near("the first stretch child's width", first, geometry.of(children.at(0)).width);
        geometry.near("the second stretch child's width", second, geometry.of(children.at(1)).width);
    }
    return checks.result();
}

/// @brief Case: two stretch siblings of weight 1 share the row equally, whatever their content.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchSiblingsShareEqually(ConformanceProbe& probe) {
    return stretchPairWidths(probe, 1, 1, 30, 30);
}

/// @brief Case: stretch siblings of weight 1 and 2 share the row one to two.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchWeightsShareInProportion(ConformanceProbe& probe) {
    return stretchPairWidths(probe, 1, 2, 20, 40);
}

/// @brief Whether every condition holds, all of them evaluated: a case reports "the setup is wrong" and skips its
///        measurements on one flag, without a short-circuit arm per condition that only a failing backend takes.
/// @param conditions The conditions.
/// @return True when none is false.
[[nodiscard]] inline bool allHold(std::initializer_list<bool> conditions) {
    return std::ranges::count(conditions, true) == std::ssize(conditions);
}

/// @brief Case: a content-sized row of two stretch texts of one and ten characters is as wide as the ten characters
///        on their own times its two weights, where the sum of their naturals would be little more than one of
///        them, and the ten-character text keeps its characters.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchRowNaturalGivesEachItsNatural(ConformanceProbe& probe) {
    Row row{.children = {sizedText("a", {.width = Sizing::stretch()}),
                         sizedText(std::string(10, 'b'), {.width = Sizing::stretch()})}};
    row.common.layout = {.alignSelf = Align::Start};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    // The same ten characters on their own: how wide they are in this backend's font, which a character is a unit
    // wide of only in a monospace one.
    Mounted const alone{probe.runtime(), probe.backend(),
                        insideColumn(sizedText(std::string(10, 'b'), {.alignSelf = Align::Start}))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const found = measured(probe, view);
    Widget const* const text = measured(probe, alone).container;
    bool const ready = allHold({found.container != nullptr, found.children.size() == 2, text != nullptr});
    checks.that(ready, "the row holds two texts");
    if (ready) {
        double const width = geometry.of(found.container).width;
        double const natural = geometry.of(text).width;
        checks.that(natural >= 8, "ten characters are " + std::to_string(natural) + " units wide on their own");
        checks.that(width >= (2 * natural) - 0.5 && width <= (2 * natural) + 1,
                    "the row is " + std::to_string(width) + " units wide, not twice its ten-character text (" +
                        std::to_string(natural) + " units)");
        double const second = geometry.of(found.children.at(1)).width;
        checks.that(second >= natural - 0.5, "the second text keeps its ten characters: it is " +
                                                 std::to_string(second) + " units wide, " + std::to_string(natural) +
                                                 " on its own");
    }
    return checks.result();
}

/// @brief Case: a stretch row nested in a content-sized stretch row keeps its children's naturals: the ten-character
///        text in it is as wide as the same characters on their own.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchRowNestedKeepsNaturals(ConformanceProbe& probe) {
    Row inner{.children = {sizedText("a", {.width = Sizing::stretch()}),
                           sizedText(std::string(10, 'b'), {.width = Sizing::stretch()})}};
    inner.common.layout = {.width = Sizing::stretch()};
    Row outer{.children = {sizedText("a", {.width = Sizing::stretch()}), ui::row(std::move(inner))}};
    outer.common.layout = {.alignSelf = Align::Start};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(outer)))};
    Mounted const alone{probe.runtime(), probe.backend(),
                        insideColumn(sizedText(std::string(10, 'b'), {.alignSelf = Align::Start}))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Measured const found = measured(probe, view);
    ContainerWidget const* const nested =
        found.children.size() == 2 && found.children.at(1) != nullptr ? asContainer(*found.children.at(1)) : nullptr;
    Widget const* const text = measured(probe, alone).container;
    std::size_t const nestedCount = nested != nullptr ? probe.childCount(*nested) : 0;
    bool const ready = allHold({nestedCount == 2, text != nullptr});
    checks.that(ready, "the outer row holds the nested row of two texts");
    if (ready) {
        double const second = geometry.of(probe.childAt(*nested, 1)).width;
        double const natural = geometry.of(text).width;
        checks.that(natural >= 8, "ten characters are " + std::to_string(natural) + " units wide on their own");
        checks.that(second >= natural - 0.5,
                    "the nested ten-character text is " + std::to_string(second) + " units wide, " +
                        std::to_string(natural) +
                        " on its own: the nested row asked for less than its children's naturals");
    }
    return checks.result();
}

/// @brief Case: a stretch child held at its minimum leaves the others to share what is left: three stretch texts in
///        a 60-unit row, the first at least 30 wide, are 30, 15 and 15, where raising the first and taking the
///        overflow from the last would give 30, 20 and 10.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchSharesFreezeAtMinimum(ConformanceProbe& probe) {
    Row row{.children = {sizedText("a", {.width = Sizing::stretch(), .minWidth = 30}),
                         sizedText("b", {.width = Sizing::stretch()}), sizedText("c", {.width = Sizing::stretch()})}};
    row.common.layout = {.width = Sizing::fixed(60)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 3, "the row holds three children");
    if (children.size() == 3) {
        geometry.near("the child held at its minimum", 30, geometry.of(children.at(0)).width);
        geometry.near("the second child's width", 15, geometry.of(children.at(1)).width);
        geometry.near("the third child's width", 15, geometry.of(children.at(2)).width);
    }
    return checks.result();
}

/// @brief Case: a content-sized spacer in a row shares the spare width as a stretch child of weight 1: beside a
///        stretch text in a 40-unit row, each is 20.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> spacerCountsAsStretch(ConformanceProbe& probe) {
    Row row{.children = {sizedText("a", {.width = Sizing::stretch()}), ui::spacer()}};
    row.common.layout = {.width = Sizing::fixed(40)};
    Mounted const view{probe.runtime(), probe.backend(), insideColumn(ui::row(std::move(row)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the row holds a text and a spacer");
    if (children.size() == 2) {
        geometry.near("the stretch text's width, beside a spacer", 20, geometry.of(children.at(0)).width);
    }
    return checks.result();
}

/// @brief Case: two stretch-height children of one and ten lines share a 20-unit column equally.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchHeightsShareByWeight(ConformanceProbe& probe) {
    std::string tall = "l";
    for (int line = 1; line < 10; ++line) {
        tall += "\nl";
    }
    Column column{
        .children = {sizedText("l", {.height = Sizing::stretch()}), sizedText(tall, {.height = Sizing::stretch()})}};
    column.common.layout = {.width = Sizing::fixed(30), .height = Sizing::fixed(20)};
    Mounted const view{probe.runtime(), probe.backend(), insideRow(ui::column(std::move(column)))};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    std::vector<Widget*> const children = measured(probe, view).children;
    checks.that(children.size() == 2, "the column holds two children");
    if (children.size() == 2) {
        geometry.near("the short child's height", 10, geometry.of(children.at(0)).height);
        geometry.near("the tall child's height", 10, geometry.of(children.at(1)).height);
    }
    return checks.result();
}

/// @brief @p lines one-character lines, as one text.
/// @param lines How many lines.
/// @return The text.
[[nodiscard]] inline std::string linesOf(int lines) {
    std::string text = "l";
    for (int line = 1; line < lines; ++line) {
        text += "\nl";
    }
    return text;
}

/// @brief Case: two stretch-height children of a panel of fixed height 24, of one and eight lines, share what is left
///        under its header equally, whatever their content.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> panelStretchHeightsShareByWeight(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    IViewBackend& backend = probe.backend();
    auto const root = backend.createStack(nullptr, Axis::Vertical);
    auto const panel = backend.createPanel(root.get());
    panel->setTitle("panel");
    panel->setLayout({.width = Sizing::fixed(30), .height = Sizing::fixed(24)});
    auto const shortText = backend.createText(panel.get());
    shortText->setText(linesOf(1));
    shortText->setLayout({.height = Sizing::stretch()});
    auto const tallText = backend.createText(panel.get());
    tallText->setText(linesOf(8));
    tallText->setLayout({.height = Sizing::stretch()});
    probe.settle();
    double const first = geometry.of(*shortText).height;
    double const second = geometry.of(*tallText).height;
    checks.that(first >= 3 && second >= 3, "the panel's stretch children are " + std::to_string(first) + " and " +
                                               std::to_string(second) + " units tall, where about 10 are left");
    geometry.near("the one-line child's height, as tall as its sibling", second, first);
    return checks.result();
}

/// @brief Case: two stretch-height children of an open dialog, of one and eight lines, share the dialog's height
///        equally, and the eight-line child keeps its eight lines: the dialog asks for twice the larger natural.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> dialogStretchHeightsShareByWeight(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    IViewBackend& backend = probe.backend();
    auto const dialog = backend.createDialog(nullptr);
    dialog->setTitle("dialog");
    auto const shortText = backend.createText(dialog.get());
    shortText->setText(linesOf(1));
    shortText->setLayout({.height = Sizing::stretch()});
    auto const tallText = backend.createText(dialog.get());
    tallText->setText(linesOf(8));
    tallText->setLayout({.height = Sizing::stretch()});
    dialog->setOpen(true);
    probe.settle();
    double const first = geometry.of(*shortText).height;
    double const second = geometry.of(*tallText).height;
    checks.that(second >= 7.5, "the eight-line child is " + std::to_string(second) + " units tall");
    geometry.near("the one-line child's height, as tall as its sibling", second, first);
    return checks.result();
}

/// @brief Case: a content-sized panel of two stretch-height children of four lines each, weighted one and two, is
///        tall enough for each to keep its four lines: the stretching children ask for `3 * max(4 / 1, 4 / 2)`, where
///        the sum of their naturals would squeeze the first to under three lines.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> contentSizedPanelKeepsItsStretchChildren(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    IViewBackend& backend = probe.backend();
    auto const root = backend.createStack(nullptr, Axis::Vertical);
    auto const panel = backend.createPanel(root.get());
    panel->setTitle("panel");
    panel->setLayout({.width = Sizing::fixed(30), .alignSelf = Align::Start});
    auto const light = backend.createText(panel.get());
    light->setText(linesOf(4));
    light->setLayout({.height = Sizing::stretch(1)});
    auto const heavy = backend.createText(panel.get());
    heavy->setText(linesOf(4));
    heavy->setLayout({.height = Sizing::stretch(2)});
    probe.settle();
    double const first = geometry.of(*light).height;
    double const second = geometry.of(*heavy).height;
    checks.that(first >= 3.5, "the weight-1 child is " + std::to_string(first) + " units tall, its text four");
    geometry.near("the weight-2 child's height, twice the first", 2 * first, second);
    return checks.result();
}

/// @brief Case: two stretch-height children of a content-sized scroll area, slot and collapsible, of one and four
///        lines, are as tall as each other and the four-line one keeps its four lines: each container asks for twice
///        the larger natural, which the equal shares then fill.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> contentContainersShareStretchHeights(ConformanceProbe& probe) {
    Checks checks;
    Geometry geometry{probe, checks};
    IViewBackend& backend = probe.backend();
    auto const root = backend.createStack(nullptr, Axis::Vertical);
    auto const scroll = backend.createScroll(root.get(), Axis::Vertical);
    auto const slot = backend.createSlot(root.get());
    auto const collapsible = backend.createCollapsible(root.get());
    collapsible->setTitle("section");
    collapsible->setOpen(true);
    std::vector<std::unique_ptr<TextWidget>> texts;
    for (ContainerWidget* const container :
         {static_cast<ContainerWidget*>(scroll.get()), static_cast<ContainerWidget*>(slot.get()),
          static_cast<ContainerWidget*>(collapsible.get())}) {
        for (int const lines : {1, 4}) {
            texts.push_back(backend.createText(container));
            texts.back()->setText(linesOf(lines));
            texts.back()->setLayout({.height = Sizing::stretch()});
        }
    }
    probe.settle();
    std::array<std::string_view, 3> const names{"scroll", "slot", "collapsible"};
    for (std::size_t container = 0; container < names.size(); ++container) {
        double const first = geometry.of(*texts.at(2 * container)).height;
        double const second = geometry.of(*texts.at((2 * container) + 1)).height;
        checks.that(second >= 3.5, "a " + std::string{names.at(container)} + "'s four-line child is " +
                                       std::to_string(second) + " units tall");
        geometry.near("a " + std::string{names.at(container)} + "'s one-line child, as tall as its sibling", second,
                      first);
    }
    return checks.result();
}

/// @brief Gives @p container two stretch-height texts of one and four lines, and checks that they are as tall as each
///        other once the probe has settled, and that the four-line one keeps its four lines.
/// @param probe     The backend under test.
/// @param container The container to fill.
/// @param what      What the container is, for the messages.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> checkStretchPair(ConformanceProbe& probe, ContainerWidget& container,
                                                                 std::string_view what) {
    Checks checks;
    Geometry geometry{probe, checks};
    auto const shortText = probe.backend().createText(&container);
    shortText->setText(linesOf(1));
    shortText->setLayout({.height = Sizing::stretch()});
    auto const tallText = probe.backend().createText(&container);
    tallText->setText(linesOf(4));
    tallText->setLayout({.height = Sizing::stretch()});
    probe.settle();
    double const first = geometry.of(*shortText).height;
    double const second = geometry.of(*tallText).height;
    checks.that(second >= 3.5, std::string{what} + "'s four-line child is " + std::to_string(second) + " units tall");
    geometry.near(std::string{what} + "'s one-line child, as tall as its sibling", second, first);
    return checks.result();
}

/// @brief Case: two stretch-height children of an open drawer, of one and four lines, are as tall as each other.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> drawerStretchHeightsShareByWeight(ConformanceProbe& probe) {
    auto const drawer = probe.backend().createDrawer(nullptr, Side::End);
    drawer->setTitle("drawer");
    drawer->setOpen(true);
    return checkStretchPair(probe, *drawer, "a drawer");
}

/// @brief Case: two stretch-height children of a tab page, of one and four lines, are as tall as each other.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> tabPageStretchHeightsShareByWeight(ConformanceProbe& probe) {
    auto const root = probe.backend().createStack(nullptr, Axis::Vertical);
    auto const tabs = probe.backend().createTabs(root.get());
    tabs->setTabs({"one"});
    auto const page = probe.backend().createSlot(tabs.get());
    tabs->setSelected(0);
    return checkStretchPair(probe, *page, "a tab page");
}

/// @brief Case: two stretch-height children of a horizontal scroll area of fixed height 20, of one and four lines,
///        are as tall as each other.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> horizontalScrollStretchHeightsShareByWeight(ConformanceProbe& probe) {
    auto const root = probe.backend().createStack(nullptr, Axis::Vertical);
    auto const scroll = probe.backend().createScroll(root.get(), Axis::Horizontal);
    scroll->setLayout({.width = Sizing::fixed(40), .height = Sizing::fixed(20)});
    return checkStretchPair(probe, *scroll, "a horizontal scroll area");
}

/// @brief Case: a stretch push button is not narrowed below its label: in a 60-unit row it is as wide as the same
///        button sized by its content, and the button beside it gives up the width.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> stretchButtonKeepsItsLabel(ConformanceProbe& probe) {
    std::string const label(40, 'b');
    auto const buttons = [&label](bool stretch) {
        Button shortButton{.label = std::string{"a"}};
        Button longButton{.label = label};
        if (stretch) {
            shortButton.common.layout = {.width = Sizing::stretch()};
            longButton.common.layout = {.width = Sizing::stretch()};
        }
        Row row{.children = {ui::button(std::move(shortButton)), ui::button(std::move(longButton))}};
        row.common.layout = stretch ? LayoutHints{.width = Sizing::fixed(60)} : LayoutHints{.alignSelf = Align::Start};
        return ui::row(std::move(row));
    };
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::column(Column{.children = {buttons(true), buttons(false)}})};
    probe.settle();
    Checks checks;
    Geometry geometry{probe, checks};
    Widget const* const sharedWidget = probe.childAt(rootContainer(view), 0);
    Widget const* const naturalWidget = probe.childAt(rootContainer(view), 1);
    ContainerWidget const* const shared = sharedWidget == nullptr ? nullptr : asContainer(*sharedWidget);
    ContainerWidget const* const natural = naturalWidget == nullptr ? nullptr : asContainer(*naturalWidget);
    checks.that(
        shared != nullptr && natural != nullptr && probe.childCount(*shared) == 2 && probe.childCount(*natural) == 2,
        "the column holds two rows of two buttons");
    if (shared != nullptr && natural != nullptr && probe.childCount(*shared) == 2 && probe.childCount(*natural) == 2) {
        double const wide = geometry.of(probe.childAt(*shared, 1)).width;
        double const reference = geometry.of(probe.childAt(*natural, 1)).width;
        checks.that(wide >= reference - 1.0, "the stretch button is " + std::to_string(wide) +
                                                 " wide, below its label's " + std::to_string(reference));
    }
    return checks.result();
}

/// @brief Case: a new spotlight is closed and its card takes no input; open, a click on a button in it runs the
///        button's action; closed again, it does not.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> spotlightCardOnlyWhileOpen(ConformanceProbe& probe) {
    int clicks = 0;
    std::unique_ptr<SpotlightWidget> const spotlight = probe.backend().createSpotlight(nullptr);
    std::unique_ptr<ButtonWidget> const next = probe.backend().createButton(spotlight.get());
    next->setLabel("Next");
    next->setOnClick([&clicks] { ++clicks; });
    probe.settle();
    probe.click(*next);
    probe.settle();
    Checks checks;
    checks.that(clicks == 0, "a click reached a button inside a new spotlight; a new spotlight is closed");
    spotlight->setOpen(true);
    probe.settle();
    probe.click(*next);
    probe.settle();
    checks.that(clicks == 1,
                "a click on a button inside an open spotlight ran its action " + std::to_string(clicks) + " times");
    spotlight->setOpen(false);
    probe.settle();
    probe.click(*next);
    probe.settle();
    checks.that(clicks == 1, "a click reached a button inside a closed spotlight");
    return checks.result();
}

/// @brief Case: a spotlight named a test id nothing carries rings nothing; a widget made later with that id is found,
///        and the handler hears it once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> spotlightFindsLateTarget(ConformanceProbe& probe) {
    std::vector<bool> heard;
    std::unique_ptr<SpotlightWidget> const spotlight = probe.backend().createSpotlight(nullptr);
    spotlight->setOnTargetShownChanged([&heard](bool shown) { heard.push_back(shown); });
    spotlight->setOpen(true);
    spotlight->setTarget(std::string{"late"});
    probe.settle();
    Checks checks;
    checks.that(!spotlight->targetShown(), "a spotlight rings a test id nothing carries");
    std::unique_ptr<StackWidget> const root = probe.backend().createStack(nullptr, Axis::Vertical);
    std::unique_ptr<ButtonWidget> const late = probe.backend().createButton(root.get());
    late->setLabel("Late");
    late->setTestId("late");
    probe.settle();
    checks.that(spotlight->targetShown(), "a target made after the spotlight named it is not shown");
    checks.that(probe.targetOf(*spotlight) == late.get(), "a target made after the spotlight named it is not ringed");
    checks.that(heard == std::vector<bool>{true},
                "the handler heard " + std::to_string(heard.size()) + " changes, not one");
    return checks.result();
}

/// @brief Case: hiding the target, hiding a container around it, and destroying it each take it out of the
///        spotlight, and showing it again brings it back; the handler hears every change.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> spotlightFollowsItsTarget(ConformanceProbe& probe) {
    std::vector<bool> heard;
    std::unique_ptr<StackWidget> const root = probe.backend().createStack(nullptr, Axis::Vertical);
    std::unique_ptr<ButtonWidget> target = probe.backend().createButton(root.get());
    target->setLabel("Target");
    target->setTestId("target");
    std::unique_ptr<SpotlightWidget> const spotlight = probe.backend().createSpotlight(nullptr);
    spotlight->setOnTargetShownChanged([&heard](bool shown) { heard.push_back(shown); });
    spotlight->setOpen(true);
    spotlight->setTarget(std::string{"target"});
    probe.settle();
    Checks checks;
    checks.that(spotlight->targetShown() && probe.targetOf(*spotlight) == target.get(),
                "a shown target is not ringed");
    target->setVisible(false);
    probe.settle();
    checks.that(!spotlight->targetShown(), "a hidden target is still shown");
    target->setVisible(true);
    probe.settle();
    checks.that(spotlight->targetShown(), "a target shown again is not ringed");
    root->setVisible(false);
    probe.settle();
    checks.that(!spotlight->targetShown(), "a target inside a hidden container is still shown");
    root->setVisible(true);
    probe.settle();
    target.reset();
    probe.settle();
    checks.that(!spotlight->targetShown() && probe.targetOf(*spotlight) == nullptr,
                "a destroyed target is still ringed");
    checks.that(heard == std::vector<bool>{true, false, true, false, true, false},
                "the handler heard " + std::to_string(heard.size()) + " changes, not six");
    return checks.result();
}

/// @brief Case: of two widgets with one test id the spotlight rings the first made that is shown.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> spotlightRingsFirstShown(ConformanceProbe& probe) {
    std::unique_ptr<StackWidget> const root = probe.backend().createStack(nullptr, Axis::Vertical);
    std::unique_ptr<ButtonWidget> const first = probe.backend().createButton(root.get());
    first->setLabel("First");
    first->setTestId("twin");
    first->setVisible(false);
    std::unique_ptr<ButtonWidget> const second = probe.backend().createButton(root.get());
    second->setLabel("Second");
    second->setTestId("twin");
    std::unique_ptr<SpotlightWidget> const spotlight = probe.backend().createSpotlight(nullptr);
    spotlight->setOpen(true);
    spotlight->setTarget(std::string{"twin"});
    probe.settle();
    Checks checks;
    checks.that(probe.targetOf(*spotlight) == second.get(), "with the first twin hidden, the second is not ringed");
    first->setVisible(true);
    probe.settle();
    checks.that(probe.targetOf(*spotlight) == first.get(), "with both twins shown, the first made is not ringed");
    return checks.result();
}

/// @brief Case: inside a spotlight a chord its content declares comes before the focused widget's own keys (Left
///        reaches the content, not a segmented select), while Enter stays the focused button's.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> spotlightContentKeysFirst(ConformanceProbe& probe) {
    std::vector<std::string> chords;
    std::vector<Key> chosen;
    int clicks = 0;
    std::unique_ptr<SpotlightWidget> const spotlight = probe.backend().createSpotlight(nullptr);
    spotlight->setOpen(true);
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column(
            {.children = {ui::select(
                              {.options = std::vector<SelectOption>{{.key = Key{std::int64_t{1}}, .label = "A"},
                                                                    {.key = Key{std::int64_t{2}}, .label = "B"}},
                               .selected = std::optional<Key>{Key{std::int64_t{2}}},
                               .onSelect = [&chosen](Key const& key) { chosen.push_back(key); },
                               .style = SelectStyle::Segmented}),
                          ui::button({.label = "Next", .onClick = [&clicks] { ++clicks; }})},
             .common = {.keys = {{.chord = "Left", .onPress = [&chords] { chords.emplace_back("Left"); }},
                                 {.chord = "Enter", .onPress = [&chords] { chords.emplace_back("Enter"); }}}}}),
        spotlight.get()};
    probe.settle();
    Widget* const select = childOf(probe, &view.root(), 0);
    Widget* const next = childOf(probe, &view.root(), 1);
    if (select == nullptr || next == nullptr) {
        return "the content mounted into a spotlight is not shown";
    }
    Checks checks;
    probe.press(*select, "Left");
    probe.settle();
    checks.that(chords == std::vector<std::string>{"Left"},
                "Left inside a spotlight did not reach the content's chord");
    checks.that(chosen.empty(), "Left inside a spotlight chose an option: the select took it first");
    probe.press(*next, "Enter");
    probe.settle();
    checks.that(clicks == 1, "Enter on a button inside a spotlight did not click it");
    checks.that(chords.size() == 1, "Enter on a button inside a spotlight reached the content's chord");
    return checks.result();
}

/// @brief A table of entries under the given columns, each cell a Text of the entry's label and its column's index.
/// @param rows    The entries; must outlive the node's mounts.
/// @param columns The columns.
/// @param options Sorting, menus and the rest.
/// @return The node.
[[nodiscard]] inline Node columnsTable(reactive::Signal<std::vector<Entry>> const& rows,
                                       std::vector<TableColumn> columns, TableOptions options) {
    std::size_t const count = columns.size();
    return ui::table<Entry>(
        std::move(columns), [&rows] { return rows.get(); }, [](Entry const& entry) { return Key{entry.id}; },
        [count](reactive::Signal<Entry> const& entry) {
            std::vector<Node> cells;
            cells.reserve(count);
            for (std::size_t column = 0; column < count; ++column) {
                cells.push_back(
                    ui::text({.text = [&entry, column] { return entry.get().label + std::to_string(column); }}));
            }
            return cells;
        },
        std::move(options));
}

/// @brief A header click as a failure message shows it.
/// @param clicks The column and the kind of click of each report.
/// @return Such as `1:Shift,0:Plain`.
[[nodiscard]] inline std::string headerClicks(std::vector<std::pair<std::size_t, HeaderClick>> const& clicks) {
    std::string text;
    for (auto const& [column, click] : clicks) {
        text +=
            (text.empty() ? "" : ",") + std::to_string(column) + (click == HeaderClick::Shift ? ":Shift" : ":Plain");
    }
    return text;
}

/// @brief Case: a `Shift`-click on a sortable header reports `Shift`, and a plain click `Plain`.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> shiftClickReportsShift(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<std::pair<std::size_t, HeaderClick>> clicks;
    Mounted const view{probe.runtime(), probe.backend(),
                       columnsTable(rows, {{.label = "Name", .sortable = true}, {.label = "Mass", .sortable = true}},
                                    {.onSort = [&clicks](std::size_t column, HeaderClick click) {
                                        clicks.emplace_back(column, click);
                                    }})};
    probe.settle();
    probe.clickHeader(view.root(), 1, HeaderClick::Shift);
    probe.settle();
    probe.clickHeader(view.root(), 0, HeaderClick::Plain);
    probe.settle();
    Checks checks;
    checks.text("the header clicks reported", "1:Shift,0:Plain", headerClicks(clicks));
    return checks.result();
}

/// @brief Case: a chain of three keys marks every header with its direction and its place, and describes it to
///        assistive technology; a chain of one key marks its header with the direction alone, and a header not in
///        the chain has no description.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> sortChainMarksHeaders(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    reactive::Signal<std::vector<TableSort>> chain{probe.runtime(),
                                                   {TableSort{.column = 1, .direction = SortDirection::Descending},
                                                    TableSort{.column = 0, .direction = SortDirection::Ascending},
                                                    TableSort{.column = 2, .direction = SortDirection::Ascending}}};
    Mounted const view{probe.runtime(), probe.backend(),
                       columnsTable(rows,
                                    {{.label = "Name", .sortable = true},
                                     {.label = "Mass", .sortable = true},
                                     {.label = "Site", .sortable = true}},
                                    {.sort = [&chain] { return chain.get(); }})};
    probe.settle();
    Checks checks;
    checks.text("Name's header in a chain of three", "Name \u25B22", probe.headerText(view.root(), 0));
    checks.text("Mass's header in a chain of three", "Mass \u25BC1", probe.headerText(view.root(), 1));
    checks.text("Site's header in a chain of three", "Site \u25B23", probe.headerText(view.root(), 2));
    checks.text("Name's description in a chain of three", "sorted ascending, key 2 of 3",
                probe.headerDescription(view.root(), 0));
    chain.set({TableSort{.column = 0, .direction = SortDirection::Descending}});
    probe.settle();
    checks.text("Name's header in a chain of one", "Name \u25BC", probe.headerText(view.root(), 0));
    checks.text("Name's description in a chain of one", "sorted descending", probe.headerDescription(view.root(), 0));
    checks.text("Mass's description out of the chain", "", probe.headerDescription(view.root(), 1));
    return checks.result();
}

/// @brief Menus that report what was chosen: a header's `Sort ascending`, a separator and `Hide column`, and the
///        table's `Columns…`.
/// @param chosen Where each choice is recorded, as its column (`-` for none) and path.
/// @return The options' `menu` and `onMenu`.
[[nodiscard]] inline TableOptions menuOptions(std::vector<std::string>& chosen) {
    TableOptions options;
    options.menu = [](std::optional<std::size_t> column) {
        if (!column) {
            return std::vector<MenuEntry>{{.label = "Columns\u2026"}};
        }
        return std::vector<MenuEntry>{{.label = "Sort ascending"}, {.separator = true}, {.label = "Hide column"}};
    };
    options.onMenu = [&chosen](std::optional<std::size_t> column, std::vector<std::size_t> const& path) {
        std::string text = column ? std::to_string(*column) : std::string{"-"};
        for (std::size_t const index : path) {
            text += "/" + std::to_string(index);
        }
        chosen.push_back(std::move(text));
    };
    return options;
}

/// @brief Case: a header's menu shows its entries, and choosing one reports the header's column and the entry's path.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> headerMenuReportsColumnAndPath(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<std::string> chosen;
    Mounted const view{
        probe.runtime(), probe.backend(),
        columnsTable(rows, {{.label = "Name"}, {.label = "Mass"}, {.label = "Site"}}, menuOptions(chosen))};
    probe.settle();
    Checks checks;
    std::vector<MenuEntry> const entries = probe.headerMenu(view.root(), 1);
    checks.that(entries.size() == 3 && entries.at(0).label == "Sort ascending" && entries.at(1).separator &&
                    entries.at(2).label == "Hide column",
                "Mass's menu shows " + std::to_string(entries.size()) +
                    " entries, not Sort ascending, a separator and Hide column");
    probe.settle();
    probe.chooseHeaderMenuEntry(view.root(), 1, {2});
    probe.settle();
    checks.that(chosen == std::vector<std::string>{"1/2"},
                "choosing Hide column in Mass's menu reported " + std::to_string(chosen.size()) +
                    " choices, not column 1 and path [2] once" + (chosen.empty() ? "" : ": " + chosen.front()));
    return checks.result();
}

/// @brief Case: the table's menu is the menu with no column: choosing its entry reports none and the path.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> tableMenuHasNoColumn(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<std::string> chosen;
    Mounted const view{probe.runtime(), probe.backend(),
                       columnsTable(rows, {{.label = "Name"}, {.label = "Mass"}}, menuOptions(chosen))};
    probe.settle();
    probe.chooseHeaderMenuEntry(view.root(), std::nullopt, {0});
    probe.settle();
    Checks checks;
    checks.that(chosen == std::vector<std::string>{"-/0"},
                "choosing the table menu's first entry reported " + std::to_string(chosen.size()) +
                    " choices, not no column and path [0] once" + (chosen.empty() ? "" : ": " + chosen.front()));
    return checks.result();
}

/// @brief Case: a column the user moves reports its column and its new place.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> columnMoveReportsPlace(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<std::pair<std::size_t, std::size_t>> moves;
    Mounted const view{probe.runtime(), probe.backend(),
                       columnsTable(rows, {{.label = "Name"}, {.label = "Mass"}, {.label = "Site"}},
                                    {.onColumnMove = [&moves](std::size_t column, std::size_t position) {
                                        moves.emplace_back(column, position);
                                    }})};
    probe.settle();
    probe.moveColumn(view.root(), 0, 1);
    probe.settle();
    Checks checks;
    checks.that(
        moves == std::vector<std::pair<std::size_t, std::size_t>>{{0, 1}},
        "moving Name to place 1 reported " + std::to_string(moves.size()) + " moves, not column 0 to place 1 once" +
            (moves.empty()
                 ? ""
                 : ": " + std::to_string(moves.front().first) + " to " + std::to_string(moves.front().second)));
    return checks.result();
}

/// @brief Case: a filtered column's header is named so for assistive technology, and an unfiltered one by its label.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> filteredHeaderIsNamed(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    Mounted const view{
        probe.runtime(), probe.backend(),
        columnsTable(rows, {{.label = "Name", .filterable = true}, {.label = "Mass", .filterable = true}},
                     {.onFilter = [](std::size_t) {}, .filtered = std::vector<std::size_t>{0}})};
    probe.settle();
    Checks checks;
    checks.text("the filtered header's name", "Name, filtered", probe.headerName(view.root(), 0));
    checks.text("the unfiltered header's name", "Mass", probe.headerName(view.root(), 1));
    return checks.result();
}

/// @brief Case: a filterable column's filter button reports its column once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> filterButtonReportsColumn(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<std::size_t> pressed;
    Mounted const view{probe.runtime(), probe.backend(),
                       columnsTable(rows, {{.label = "Name"}, {.label = "Mass", .filterable = true}},
                                    {.onFilter = [&pressed](std::size_t column) { pressed.push_back(column); }})};
    probe.settle();
    probe.pressFilter(view.root(), 1);
    probe.settle();
    Checks checks;
    checks.that(
        pressed == std::vector<std::size_t>{1},
        "pressing Mass's filter button reported " + std::to_string(pressed.size()) + " presses, not column 1 once");
    return checks.result();
}

/// @brief Case: a column group's filter button in the group row reports the group once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> groupFilterButtonReportsGroup(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<std::size_t> pressed;
    Mounted const view{
        probe.runtime(), probe.backend(),
        columnsTable(rows, {{.label = "Name"}, {.label = "Mass"}, {.label = "Site"}},
                     {.columnGroups = std::vector<TableColumnGroup>{{.label = "Place", .first = 1, .count = 2}},
                      .onGroupFilter = [&pressed](std::size_t group) { pressed.push_back(group); }})};
    probe.settle();
    probe.pressGroupFilter(view.root(), 0);
    probe.settle();
    Checks checks;
    checks.that(
        pressed == std::vector<std::size_t>{0},
        "pressing Place's filter button reported " + std::to_string(pressed.size()) + " presses, not group 0 once");
    return checks.result();
}

/// @brief Case: `Ctrl+C` on a focused table reports a copy once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> ctrlCReportsCopy(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    int copies = 0;
    Mounted const view{probe.runtime(), probe.backend(),
                       columnsTable(rows, {{.label = "Name"}}, {.onCopy = [&copies] { ++copies; }})};
    probe.settle();
    probe.press(view.root(), "Ctrl+C");
    probe.settle();
    Checks checks;
    checks.that(copies == 1, "Ctrl+C on the table asked to copy " + std::to_string(copies) + " times, not once");
    return checks.result();
}

/// @brief Case: `copyText` puts its text on the clipboard, where the probe reads it back.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> copyTextReachesClipboard(ConformanceProbe& probe) {
    Checks checks;
    checks.that(probe.backend().copyText("a\tb"), "copyText reported no clipboard");
    probe.settle();
    checks.text("the clipboard", "a\tb", probe.clipboardText());
    return checks.result();
}

/// @brief Case: a table over the source of `clickPassesOverSummary` with a bound highlight. No row is marked before
///        one is bound; the bound row is marked; the mark follows to another row and goes with the binding. Nothing is
///        selected or reported meanwhile.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> highlightMarksItsRow(ConformanceProbe& probe) {
    reactive::Signal<std::optional<TableHighlight>> highlight{probe.runtime(), std::nullopt};
    std::vector<SelectionReport> reports;
    TableOptions options{.selectionMode = SelectionMode::Multiple,
                         .onSelectionChange = [&reports](std::vector<Key> keys, SelectionChange change) {
                             reports.push_back({.keys = std::move(keys), .change = change});
                         }};
    options.highlight = [&highlight] { return highlight.get(); };
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::table({TableColumn{.id = "name", .label = "Name"}}, summarySource(probe), std::move(options))};
    probe.settle();
    auto const marked = [&probe, &view] {
        std::optional<std::size_t> const row = probe.highlightedRow(view.root());
        return row ? std::to_string(*row) : std::string{"none"};
    };
    Checks checks;
    checks.text("the row marked before a highlight is bound", "none", marked());
    highlight.set(TableHighlight{.key = Key{std::int64_t{3}}, .row = 3});
    probe.settle();
    checks.text("the row marked for a highlight on c", "3", marked());
    highlight.set(TableHighlight{.key = Key{std::int64_t{2}}, .row = 2});
    probe.settle();
    checks.text("the row marked once the highlight moved to b", "2", marked());
    highlight.set(std::nullopt);
    probe.settle();
    checks.text("the row marked once the highlight went", "none", marked());
    checks.text("the rows selected by a highlight", "", rowTexts(probe.selectedRows(view.root())));
    checks.that(reports.empty(), "a highlight reported a selection");
    return checks.result();
}

/// @brief Case: a column with a unit draws it after its label and names it to assistive technology; a column without
///        one draws and says its label alone.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> headerShowsItsUnit(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), {{.id = 1, .label = "a"}}};
    Mounted const view{probe.runtime(), probe.backend(),
                       columnsTable(rows,
                                    {{.label = "Name", .width = Sizing::fixed(12)},
                                     {.label = "Mass", .width = Sizing::fixed(12), .unit = "kg"}},
                                    {})};
    probe.settle();
    Checks checks;
    checks.text("the header of a column without a unit", "Name", probe.headerText(view.root(), 0));
    checks.text("the header of a column in kg", "Mass [kg]", probe.headerText(view.root(), 1));
    checks.text("the accessible name of a column without a unit", "Name", probe.headerName(view.root(), 0));
    checks.text("the accessible name of a column in kg", "Mass, kg", probe.headerName(view.root(), 1));
    return checks.result();
}

/// @brief Case: in a `Multiple` table where nothing was clicked, Down moves the current row and Shift+Down then
///        selects from the row it leaves to the next, reported as `Replace`; a second Shift+Down keeps that start.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> rangeWithoutAnchorStartsAtCurrent(ConformanceProbe& probe) {
    reactive::Signal<std::vector<Entry>> const rows{probe.runtime(), fourEntries()};
    std::vector<SelectionReport> reports;
    Mounted const view{probe.runtime(), probe.backend(), reportingTable(rows, SelectionMode::Multiple, reports)};
    probe.settle();
    // A backend may start with the first row current or with none, so the start is fixed by going to the top.
    for (std::string_view const chord : {"Down", "Down", "Up", "Up", "Up"}) {
        probe.press(view.root(), chord);
        probe.settle();
    }
    probe.press(view.root(), "Down");
    probe.settle();
    Checks checks;
    checks.text("the rows selected by the arrows alone", "", rowTexts(probe.selectedRows(view.root())));
    probe.press(view.root(), "Shift+Down");
    probe.settle();
    checks.text("the report of Shift+Down from b without an anchor", "2,3/replace", lastReport(reports));
    probe.press(view.root(), "Shift+Down");
    probe.settle();
    checks.text("the report of a second Shift+Down", "2,3,4/replace", lastReport(reports));
    checks.text("the rows selected at the end", "1,2,3", rowTexts(probe.selectedRows(view.root())));
    return checks.result();
}

/// @brief Case: a read-only check box, slider and segmented select report nothing when driven, and report once
///        editable again, so the silence is the read-only state's and not the probe's.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> readOnlyControlsTakeNoChange(ConformanceProbe& probe) {
    reactive::Signal<bool> readonly{probe.runtime(), true};
    std::string changes;
    FieldState const field{.readonly = [&readonly] { return readonly.get(); }};
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column(
            {.children = {
                 ui::checkbox(
                     {.label = "Dry", .onToggle = [&changes](bool) { changes += "checkbox "; }, .field = field}),
                 ui::slider({.value = std::int64_t{5},
                             .maximum = 10,
                             .onChange = [&changes](std::int64_t) { changes += "slider "; },
                             .field = field}),
                 ui::select({.options = std::vector<SelectOption>{{.key = Key{std::int64_t{1}}, .label = "A"},
                                                                  {.key = Key{std::int64_t{2}}, .label = "B"}},
                             .selected = std::optional<Key>{Key{std::int64_t{1}}},
                             .onSelect = [&changes](Key const&) { changes += "select "; },
                             .style = SelectStyle::Segmented,
                             .field = field}),
             }})};
    probe.settle();
    Widget* const box = childOf(probe, &view.root(), 0);
    Widget* const slider = childOf(probe, &view.root(), 1);
    Widget* const select = childOf(probe, &view.root(), 2);
    if (box == nullptr || slider == nullptr || select == nullptr) {
        return "a Column does not show its three fields";
    }
    auto const drive = [&] {
        probe.click(*box);
        probe.settle();
        probe.press(*slider, "Right");
        probe.settle();
        probe.press(*select, "Right");
        probe.settle();
    };
    drive();
    Checks checks;
    checks.text("the changes read-only fields reported", "", changes);
    readonly.set(false);
    probe.settle();
    drive();
    checks.text("the changes the fields reported once editable", "checkbox slider select ", changes);
    return checks.result();
}

/// @brief A picture every toolkit decodes: 30 by 30 white pixels, as a PNG.
/// @return It.
[[nodiscard]] inline ImageSource whitePicture() {
    static constexpr std::string_view kPng{
        "\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\0\x1e\0\0\0\x1e\x01\0\0\0\0\x13\x4b\x93\x0f\0\0\0\x11IDAT"
        "\x78\xda\x63\xf8\xff\xff\xff\x1f\x86\xc1\x46\0\0\xed\x95\x77\x2f\xcd\x92\x56\x3c\0\0\0\0IEND\xae\x42\x60"
        "\x82",
        74};
    return ImageSource{
        .state = ImageSource::State::Ready, .bytes = imageBytes(std::string{kPng}), .mediaType = "image/png"};
}

/// @brief Case: the arrows, Home and End go through an image's regions, Enter reports the current one, a key at an end
///        is the container's, the current region is kept by its id when the list changes, and what comes near is
///        reported once.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> imageRegionKeys(ConformanceProbe& probe) {
    auto const band = [](std::string name, double top) {
        return ImageRegion{.id = std::move(name), .x = 0, .y = top, .width = 30, .height = 10};
    };
    reactive::Signal<std::vector<ImageRegion>> regions{
        probe.runtime(), std::vector<ImageRegion>{band("a", 0), band("b", 10), band("c", 20)}};
    std::vector<std::string> reported;
    std::vector<std::string> near;
    std::vector<std::string> left;
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::column(
            {.children = {ui::image(
                 {.source = whitePicture(),
                  .alt = "sheet",
                  .regions = [&regions] { return regions.get(); },
                  .onRegion = [&reported](std::string const& name) { reported.push_back(name); },
                  .onRegionHover =
                      [&near](std::optional<std::string> const& name) { near.push_back(name.value_or("none")); }})},
             .common = {.keys = {{.chord = "Up", .onPress = [&left] { left.emplace_back("Up"); }},
                                 {.chord = "Down", .onPress = [&left] { left.emplace_back("Down"); }}}}})};
    probe.settle();
    Widget* const image = childOf(probe, &view.root(), 0);
    if (image == nullptr) {
        return "the image is not shown";
    }
    Checks checks;
    // A toolkit may decode the picture on another thread, and no key does anything before it has.
    for (int tries = 0; tries < 400 && reported.empty(); ++tries) {
        probe.press(*image, "Enter");
        probe.settle();
        if (reported.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
    }
    auto const after = [&](std::initializer_list<std::string_view> chords) {
        reported.clear();
        for (std::string_view const chord : chords) {
            probe.press(*image, chord);
            probe.settle();
        }
        return reported.empty() ? std::string{"nothing"} : reported.back();
    };
    checks.text("Enter on a new image reports", "a", after({"Enter"}));
    checks.text("Down and Enter report", "b", after({"Down", "Enter"}));
    checks.text("End and Enter report", "c", after({"End", "Enter"}));
    checks.that(left.empty(), "a key that moved through the regions reached the container too");
    checks.text("Down at the last region leaves it on", "c", after({"Down", "Enter"}));
    checks.that(left == std::vector<std::string>{"Down"}, "Down at the last region did not reach the container");
    std::string heard;
    for (std::string const& name : near) {
        heard += name + " ";
    }
    checks.text("the regions onRegionHover told", "a b c ", heard);
    regions.set({band("c", 0), band("d", 10)});
    probe.settle();
    checks.text("after the list changed, Enter reports", "c", after({"Enter"}));
    checks.text("Down in the new list reports", "d", after({"Down", "Enter"}));
    checks.text("Home and Enter report", "c", after({"Home", "Enter"}));
    left.clear();
    checks.text("Up at the first region leaves it on", "c", after({"Up", "Enter"}));
    checks.that(left == std::vector<std::string>{"Up"}, "Up at the first region did not reach the container");
    return checks.result();
}

/// @brief Case: a searched Select gathers its options by group, lists those whose label or detail has the text, and
///        reports the key chosen from what it lists; a new opening starts without a text.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> selectSearchesItsOptions(ConformanceProbe& probe) {
    using Rows = std::vector<std::string>;
    auto const option = [](std::string const& key, std::string label, std::string group, std::string detail) {
        return SelectOption{
            .key = Key{key}, .label = std::move(label), .group = std::move(group), .detail = std::move(detail)};
    };
    std::vector<std::string> chosen;
    reactive::Signal<std::optional<Key>> selected{probe.runtime(), std::nullopt};
    Mounted const view{
        probe.runtime(), probe.backend(),
        ui::select({.options = std::vector<SelectOption>{option("cpp", "C++", "Languages", "42 bookmarks"),
                                                         option("qt", "Qt", "Libraries", ""),
                                                         option("any", "Any tag", "", ""),
                                                         option("rust", "Rust", "Languages", "7 BOOKS")},
                    .selected = [&selected] { return selected.get(); },
                    .onSelect =
                        [&](Key const& key) {
                            chosen.push_back(std::get<std::string>(key));
                            selected.set(key);
                        },
                    .search = SelectSearch::Client})};
    probe.settle();
    Checks checks;
    probe.openSelect(view.root());
    probe.settle();
    checks.that(probe.listedRows(view.root()) == Rows{"Any tag", "# Languages, 2", "C++, 42 bookmarks, Languages",
                                                      "Rust, 7 BOOKS, Languages", "# Libraries, 1", "Qt, Libraries"},
                "the open list does not show the options by group");
    probe.searchSelect(view.root(), "book");
    probe.settle();
    checks.that(probe.listedRows(view.root()) ==
                    Rows{"# Languages, 2", "C++, 42 bookmarks, Languages", "Rust, 7 BOOKS, Languages"},
                "the list does not show the options whose detail has the text, whatever its case");
    probe.searchSelect(view.root(), "zzz");
    probe.settle();
    checks.that(probe.listedRows(view.root()).empty(), "a text no option has still lists some");
    probe.searchSelect(view.root(), "ru");
    probe.settle();
    probe.chooseListed(view.root(), 1);
    probe.settle();
    checks.that(chosen == std::vector<std::string>{"rust"}, "choosing the option found did not report its key");
    checks.text("a Select shows the option found", "Rust", probe.textOf(view.root()));
    probe.openSelect(view.root());
    probe.settle();
    checks.that(probe.listedRows(view.root()).size() == 6, "opened again, the list still keeps the last text");
    return checks.result();
}

/// @brief Case: a Select whose server searches reports each text and filters nothing, keeps showing a chosen option
///        the answer lacks, and keeps its text when an answer arrives.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> selectSearchesOnTheServer(ConformanceProbe& probe) {
    using Rows = std::vector<std::string>;
    using Options = std::vector<SelectOption>;
    SelectOption const one{.key = Key{std::int64_t{1}}, .label = "One"};
    SelectOption const two{.key = Key{std::int64_t{2}}, .label = "Two"};
    reactive::Signal<Options> options{probe.runtime(), Options{one}};
    reactive::Signal<std::optional<Key>> selected{probe.runtime(), std::optional<Key>{Key{std::int64_t{9}}}};
    std::vector<std::string> searched;
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::select({.options = [&options] { return options.get(); },
                                   .selected = [&selected] { return selected.get(); },
                                   .onSelect = [&selected](Key const& key) { selected.set(key); },
                                   .search = SelectSearch::Server,
                                   .onSearch = [&searched](std::string const& text) { searched.push_back(text); },
                                   .chosenLabels = std::vector<std::string>{"Nine"}})};
    probe.settle();
    Checks checks;
    checks.text("a Select shows the text given for a chosen key its options lack", "Nine", probe.textOf(view.root()));
    probe.openSelect(view.root());
    probe.settle();
    checks.that(searched.empty(), "opening a list that was never searched reported a text");
    probe.searchSelect(view.root(), "tw");
    probe.settle();
    checks.that(!searched.empty() && searched.back() == "tw", "the text typed was not reported");
    checks.that(probe.listedRows(view.root()) == Rows{"One"},
                "a list the server searches filtered its options itself");
    options.set({two});
    probe.settle();
    checks.that(probe.listedRows(view.root()) == Rows{"Two"}, "the open list does not show the answer");
    probe.chooseListed(view.root(), 0);
    probe.settle();
    options.set({one});
    probe.settle();
    checks.text("a Select shows the option chosen from an earlier answer", "Two", probe.textOf(view.root()));
    searched.clear();
    probe.openSelect(view.root());
    probe.settle();
    checks.that(searched == std::vector<std::string>{""}, "opening again did not report that the text is empty now");
    return checks.result();
}

/// @brief Case: a Select of several options reports every chosen key in the order chosen, keeps its list open, and
/// keeps
///        a chosen key its options lack.
/// @param probe The backend under test.
/// @return `nullopt`, or what went wrong.
[[nodiscard]] inline std::optional<std::string> selectChoosesSeveral(ConformanceProbe& probe) {
    using Rows = std::vector<std::string>;
    using Keys = std::vector<Key>;
    auto const key = [](std::int64_t value) { return Key{value}; };
    reactive::Signal<Keys> chosen{probe.runtime(), Keys{key(9)}};
    Mounted const view{probe.runtime(), probe.backend(),
                       ui::select({.options = std::vector<SelectOption>{{.key = key(1), .label = "One"},
                                                                        {.key = key(2), .label = "Two"},
                                                                        {.key = key(3), .label = "Three"}},
                                   .multiple = true,
                                   .chosen = [&chosen] { return chosen.get(); },
                                   .onChosen = [&chosen](Keys const& keys) { chosen.set(keys); }})};
    probe.settle();
    Checks checks;
    probe.openSelect(view.root());
    probe.settle();
    auto const choose = [&](std::size_t row) {
        probe.chooseListed(view.root(), row);
        probe.settle();
    };
    choose(2);
    choose(0);
    checks.that(chosen.peek() == Keys{key(9), key(3), key(1)}, "the keys chosen are not reported in the order chosen");
    checks.that(probe.listedRows(view.root()) == Rows{"One [3]", "Two", "Three [2]"},
                "the open list does not show each chosen option's place");
    checks.text("a Select of several shows what is chosen", "Three, One", probe.textOf(view.root()));
    choose(2);
    checks.that(chosen.peek() == Keys{key(9), key(1)}, "choosing a chosen option did not take it out");
    chosen.set({key(2)});
    probe.settle();
    checks.text("a Select of several shows what it is given", "Two", probe.textOf(view.root()));
    return checks.result();
}

}  // namespace detail

/// @brief The spotlight's cases, which every backend that runs guided tours passes. They are their own list, so a
///        backend runs them once it draws a spotlight.
/// @return The cases.
[[nodiscard]] inline std::span<ConformanceCase const> spotlightConformanceCases() {
    static std::array<ConformanceCase, 5> const cases{{
        {.name = "a spotlight's card takes input only while it is open", .run = detail::spotlightCardOnlyWhileOpen},
        {.name = "a spotlight finds a target made after it was named", .run = detail::spotlightFindsLateTarget},
        {.name = "hiding or destroying a spotlight's target flips targetShown and tells the handler",
         .run = detail::spotlightFollowsItsTarget},
        {.name = "of two widgets with one test id a spotlight rings the first one shown",
         .run = detail::spotlightRingsFirstShown},
        {.name = "inside a spotlight a chord its content declares comes before the focused widget's own keys",
         .run = detail::spotlightContentKeysFirst},
    }};
    return cases;
}

/// @brief The layout cases: where a backend that lays widgets out draws them. Run each on a fresh probe whose
///        `boundsOf` reads geometry; a probe that reads none fails every one.
/// @return The cases.
[[nodiscard]] inline std::span<ConformanceCase const> layoutConformanceCases() {
    static std::array<ConformanceCase, 62> const cases{{
        {.name = "a stretch child's maximum caps its share along a row, and its sibling takes the rest",
         .run = detail::maximumCapsStretchShare},
        {.name = "a content child is at least its minimum wide along a row", .run = detail::minimumWidensContent},
        {.name = "a stretch child's maximum caps it across a column", .run = detail::maximumCapsAcross},
        {.name = "a stretch child's maximum height caps its share down a column",
         .run = detail::maximumCapsStretchHeight},
        {.name = "a row centres a child across it", .run = detail::rowCentresAcross},
        {.name = "a column's justify places its spare height", .run = detail::columnJustifies},
        {.name = "a capped child is centred by its own alignment or its column's", .run = detail::cappedChildCentres},
        {.name = "a table column's end alignment places a badge cell at its end", .run = detail::endColumnPlacesBadge},
        {.name = "a table column's valign places a cell at its row's top or bottom",
         .run = detail::columnPlacesCellsDownRow},
        {.name = "a table's heading row spans every column", .run = detail::headingSpansColumns},
        {.name = "a table cell that spans three rows is drawn over all three",
         .run = detail::spanningCellCoversItsRows},
        {.name = "a click on a spanning cell's covered part selects the row that gives the span",
         .run = detail::clickOnSpanningCellSelectsItsRow},
        {.name = "a stretching scroll above a bar keeps the bar at its column's end",
         .run = detail::stretchingScrollKeepsBarAtEnd},
        {.name = "a scrollable slot scrolls a content-height child and fills with a stretching one",
         .run = detail::scrollableSlotScrolls},
        {.name = "grid tracks of fixed and stretch width", .run = detail::gridTracksSizeColumns},
        {.name = "a grid's columns without tracks are equal", .run = detail::gridColumnsAreEqual},
        {.name = "a content-sized grid without tracks is its widest cell times its columns",
         .run = detail::gridColumnsNaturalIsWidestTimesColumns},
        {.name = "a grid's columns follow its width when it gives a least column width",
         .run = detail::gridColumnsFollowWidth},
        {.name = "a grid keeps all its columns when its width holds them exactly",
         .run = detail::gridKeepsColumnsWhenRoom},
        {.name = "a grid narrower than one least column shows one column", .run = detail::gridFallsToOneColumn},
        {.name = "a grid's gap counts in how many least columns fit", .run = detail::gridGapCounts},
        {.name = "a grid whose columns drop grows down and pushes what follows it", .run = detail::gridDropGrowsDown},
        {.name = "a key-value's caption width sets its value column",
         .run = detail::keyValueCaptionWidthSetsTheValueColumn},
        {.name = "a centred track centres a label-width cell", .run = detail::centredTrackCentresBadge},
        {.name = "a chart's content size is 40 by 8 units", .run = detail::chartHasContentSize},
        {.name = "a sheet fills the surface", .run = detail::sheetFillsSurface},
        {.name = "a panel taller than its content keeps the content under its header",
         .run = detail::panelContentStartsAtTop},
        {.name = "a stretching splitter's panes fill it, and a pinned pane keeps its bar at its bottom",
         .run = detail::splitterPanesFillIt},
        {.name = "a stretching child of a scrollable slot below its minimum height scrolls",
         .run = detail::stretchingChildBelowMinimumScrolls},
        {.name = "a slot showing a one-row ForEach whose holder stretches fills the slot",
         .run = detail::slotShowingStretchingForEachFills},
        {.name = "a wrapping row starts a line only when out of room",
         .run = detail::wrappingRowStartsLineWhenOutOfRoom},
        {.name = "a stretch child of a wrapping row takes its line's spare width",
         .run = detail::wrappingRowStretchTakesLineSpare},
        {.name = "a small push button is narrower than a normal one with the same label",
         .run = detail::smallButtonIsNarrower},
        {.name = "a column with wrap: false keeps its cells to one line",
         .run = detail::noWrapColumnKeepsCellsToOneLine},
        {.name = "a column's padding insets its children", .run = detail::paddingInsetsChildren},
        {.name = "a stack's two-step padding insets its ends and its sides apart",
         .run = detail::twoStepPaddingInsetsEndsAndSidesApart},
        {.name = "a square push button is narrower than a normal one with the same label",
         .run = detail::squareButtonIsNarrower},
        {.name = "a bleeding child spans its padded column's width while a sibling stays inset",
         .run = detail::bleedingChildSpansPaddedColumn},
        {.name = "a bleeding child of a panel with two children reaches the frame's inner edges",
         .run = detail::bleedingChildOfHeldPanelReachesFrame},
        {.name = "a bleeding child of a tab page reaches the tabs node's edges, also while the page scrolls",
         .run = detail::bleedingChildOfTabPageReachesNodeEdges},
        {.name = "an end-aligned text draws its line at the end of its width", .run = detail::textAlignEnd},
        {.name = "a percent child takes its share of the row, and its stretch sibling the rest",
         .run = detail::percentSharesItsRow},
        {.name = "a percent child's share stops at its maximum", .run = detail::percentClampedByMaximum},
        {.name = "a splitter without matching sizes places its panes by their own sizing",
         .run = detail::splitterPlacesPanesBySizing},
        {.name = "a splitter holds its panes within their width bounds", .run = detail::splitterHonoursPaneBounds},
        {.name = "a badge given a fixed width below its label is raised to its natural width",
         .run = detail::fixedBadgeRaisedToItsNaturalWidth},
        {.name = "a badge given a percent width below its label is raised to its natural width",
         .run = detail::percentBadgeRaisedToItsNaturalWidth},
        {.name = "two stretch siblings of weight 1 share a row equally, whatever their content",
         .run = detail::stretchSiblingsShareEqually},
        {.name = "stretch siblings share a row in proportion to their weights",
         .run = detail::stretchWeightsShareInProportion},
        {.name = "a content-sized row of stretch children gives each its natural width",
         .run = detail::stretchRowNaturalGivesEachItsNatural},
        {.name = "a stretch row nested in a content-sized stretch row keeps its children's naturals",
         .run = detail::stretchRowNestedKeepsNaturals},
        {.name = "a stretch child held at its minimum leaves the others to share the rest",
         .run = detail::stretchSharesFreezeAtMinimum},
        {.name = "a content-sized spacer shares a row as a stretch child of weight 1",
         .run = detail::spacerCountsAsStretch},
        {.name = "stretch-height children share a column by weight, whatever their content",
         .run = detail::stretchHeightsShareByWeight},
        {.name = "a panel's stretch-height children share its height by weight, whatever their content",
         .run = detail::panelStretchHeightsShareByWeight},
        {.name = "a dialog's stretch-height children share its height by weight, whatever their content",
         .run = detail::dialogStretchHeightsShareByWeight},
        {.name = "a content-sized panel is tall enough for each of its stretch-height children's content",
         .run = detail::contentSizedPanelKeepsItsStretchChildren},
        {.name = "a content-sized scroll area, slot and collapsible share their stretch-height children by weight",
         .run = detail::contentContainersShareStretchHeights},
        {.name = "a drawer's stretch-height children share its height by weight, whatever their content",
         .run = detail::drawerStretchHeightsShareByWeight},
        {.name = "a tab page's stretch-height children share its height by weight, whatever their content",
         .run = detail::tabPageStretchHeightsShareByWeight},
        {.name = "a horizontal scroll area's stretch-height children share its height by weight",
         .run = detail::horizontalScrollStretchHeightsShareByWeight},
        {.name = "a stretch push button keeps its label's width", .run = detail::stretchButtonKeepsItsLabel},
    }};
    return cases;
}

/// @brief Every conformance case, in a fixed order.
///
/// Run each on a fresh probe; `nullopt` is a pass, anything else is the failure message. A backend's test suite
/// loops over these with its own `ConformanceProbe`.
/// @return The cases.
[[nodiscard]] inline std::span<ConformanceCase const> conformanceCases() {
    static std::array<ConformanceCase, 91> const cases{{
        {.name = "a Text shows its constant text", .run = detail::textShowsItsText},
        {.name = "a bound Text updates once per batch and not for an equal write",
         .run = detail::boundTextUpdatesOncePerChange},
        {.name = "visible and enabled follow their bindings", .run = detail::visibleAndEnabledFollowBindings},
        {.name = "a click runs the button's action once", .run = detail::clickReachesAction},
        {.name = "typing reaches onChange and a value set by the application is not echoed",
         .run = detail::typingWithoutEcho},
        {.name = "a Switch shows the selected case and nothing for a key without one",
         .run = detail::switchShowsSelectedCase},
        {.name = "Tabs mount a page on first selection and show only the selected one",
         .run = detail::tabsMountPagesLazily},
        {.name = "a ForEach updates a kept row in place", .run = detail::forEachUpdatesInPlace},
        {.name = "a ForEach follows inserts, removals and reorders", .run = detail::forEachInsertsRemovesReorders},
        {.name = "a moved widget keeps its native state", .run = detail::movedRowKeepsNativeState},
        {.name = "moved content keeps its native state", .run = detail::movedContentKeepsNativeState},
        {.name = "a Dialog holds its content only while open", .run = detail::dialogHoldsContentWhileOpen},
        {.name = "a new Dialog is closed and a closed Dialog takes no input", .run = detail::closedDialogTakesNoInput},
        {.name = "a widget inside a hidden, disabled or collapsed container takes no input",
         .run = detail::unreachableWidgetsTakeNoInput},
        {.name = "a setter given the text a field shows keeps the cursor", .run = detail::unchangedTextKeepsCursor},
        {.name = "setCursor moves a field's cursor, clamps it and keeps it at a code point's start",
         .run = detail::setCursorMovesTheCursor},
        {.name = "a text field shows what the document makes of an edit", .run = detail::textInputIsControlled},
        {.name = "a dismissal the document refuses leaves the dialog open",
         .run = detail::refusedDismissalKeepsDialogOpen},
        {.name = "no setter calls a handler", .run = detail::settersCallNoHandler},
        {.name = "a Select marks the requested key whenever its options contain it",
         .run = detail::selectReResolvesRequestedKey},
        {.name = "a Table reports a user's selection as exactly the existing rows selected",
         .run = detail::tableReportsExistingSelectedRows},
        {.name = "a Table shows a user's selection with no selection bound",
         .run = detail::tableShowsUnboundUserSelection},
        {.name = "a hidden Table cell keeps its column", .run = detail::hiddenCellKeepsItsColumn},
        {.name = "no handler runs after its widget was destroyed", .run = detail::noHandlerAfterDestruction},
        {.name = "a handler may destroy its own widget", .run = detail::handlerMayDestroyItsWidget},
        {.name = "a drag onto an accepting target delivers the key", .run = detail::dragOntoAcceptingTarget},
        {.name = "a drag onto a refusing target delivers nothing", .run = detail::dragOntoRefusingTarget},
        {.name = "a drop target without accepts takes every key", .run = detail::dropTargetWithoutAcceptsTakesAll},
        {.name = "a drop reports where on the target it landed", .run = detail::dropReportsItsPosition},
        {.name = "a tree reports what its keys and its drags do", .run = detail::treeReportsKeysAndMoves},
        {.name = "a chord goes to the innermost widget that declares it", .run = detail::innermostChordWins},
        {.name = "a chord pressed inside a hidden container runs nothing", .run = detail::hiddenChordRunsNothing},
        {.name = "a chord the focused widget declares comes before its own key", .run = detail::ownChordBeforeOwnKey},
        {.name = "a focused button takes Enter before its ancestors' chords",
         .run = detail::ownKeyBeforeAncestorChord},
        {.name = "a submitting field in a dialog takes Enter from the dialog",
         .run = detail::submittingFieldTakesEnter},
        {.name = "a field without a submit commits on Enter and lets the dialog have it",
         .run = detail::fieldWithoutSubmitPassesEnterOn},
        {.name = "a check box toggles on Space and lets the dialog have Enter",
         .run = detail::checkboxTakesSpaceNotEnter},
        {.name = "a field's own Enter chord comes before its commit and submit",
         .run = detail::fieldChordBeforeSubmit},
        {.name = "the first autofocus widget in document order has focus", .run = detail::firstAutofocusWins},
        {.name = "a menu reports only an enabled entry without a submenu",
         .run = detail::onlyEnabledMenuLeavesAreChosen},
        {.name = "a read-only input takes no edit", .run = detail::readOnlyInputTakesNoEdit},
        {.name = "a dismissed banner reports it and stays shown", .run = detail::dismissedBannerStays},
        {.name = "a closed collapsible's content takes no input, its header does",
         .run = detail::closedCollapsibleKeepsItsHeader},
        {.name = "a drop zone takes a drop whole or refuses it whole", .run = detail::dropZoneTakesWholeDrops},
        {.name = "a click selects only its row, and a Ctrl-click toggles one and keeps the rest",
         .run = detail::clickSelectsCtrlClickToggles},
        {.name = "a Shift-click selects the rows from the anchor, in place of the rest",
         .run = detail::shiftClickSelectsRange},
        {.name = "a Ctrl-click on a selection of the view reports every other marked key and keeps the view",
         .run = detail::viewToggleActsOnItsKey},
        {.name = "Ctrl-clicks on a selection of the view before the caller answers each count every earlier one",
         .run = detail::viewTogglesBeforeAnAnswerAccumulate},
        {.name = "a Shift-click on a selection of the view ends it", .run = detail::viewRangeEndsTheView},
        {.name = "Ctrl+A on a selection of the view reads its marks and ends it",
         .run = detail::viewSelectAllReadsItsMarks},
        {.name = "a focused table takes Ctrl+A in multiple mode, passes it on in single mode, and Enter activates",
         .run = detail::tableTakesItsKeys},
        {.name = "a click on a sortable header asks to sort by it, and no other header or setter does",
         .run = detail::headerClickAsksToSort},
        {.name = "a heading row is never selected, by Ctrl+A or a click", .run = detail::headingIsNeverSelected},
        {.name = "relabelled tabs keep the highlighted tab and its page", .run = detail::relabelledTabsKeepHighlight},
        {.name = "a button-style menu reports the entry past a separator, and never the separator",
         .run = detail::buttonMenuSkipsSeparator},
        {.name = "a removable badge reports its removal once", .run = detail::removableBadgeReportsRemoval},
        {.name = "a chart shows its current summary", .run = detail::chartShowsCurrentSummary},
        {.name = "a Text with spans reads as its runs' characters", .run = detail::textSpansReadAsCharacters},
        {.name = "a field's description is its accessible description, after its messages",
         .run = detail::fieldDescriptionFollowsErrors},
        {.name = "an open dialog's description is its accessible description",
         .run = detail::dialogDescriptionFollowsBinding},
        {.name = "a segmented select chooses with the arrows and lets Enter go on",
         .run = detail::segmentedSelectTakesArrows},
        {.name = "a list entry's content is the entry's: one click, wherever it lands",
         .run = detail::entryContentIsTheEntrys},
        {.name = "an unlabelled steps indicator still names its current step",
         .run = detail::unlabelledStepsNameTheirCurrentStep},
        {.name = "a stack told it is the head bar keeps its children", .run = detail::headBarKeepsItsChildren},
        {.name = "table: a Shift-click on a sortable header reports Shift, a plain click Plain",
         .run = detail::shiftClickReportsShift},
        {.name = "table: a chain of three keys marks every header with its place",
         .run = detail::sortChainMarksHeaders},
        {.name = "table: a header's menu shows its entries and choosing one reports the column and the path",
         .run = detail::headerMenuReportsColumnAndPath},
        {.name = "table: the table's menu is the menu with no column", .run = detail::tableMenuHasNoColumn},
        {.name = "table: a column moved by the user reports its column and new place",
         .run = detail::columnMoveReportsPlace},
        {.name = "table: a filtered column's header is named so", .run = detail::filteredHeaderIsNamed},
        {.name = "table: Ctrl+C on a focused table reports a copy", .run = detail::ctrlCReportsCopy},
        {.name = "backend: copyText puts its text on the clipboard", .run = detail::copyTextReachesClipboard},
        {.name = "table: a filterable header's filter button reports its column",
         .run = detail::filterButtonReportsColumn},
        {.name = "table: a group's filter button reports the group", .run = detail::groupFilterButtonReportsGroup},
        {.name = "a slider shows and announces its value text", .run = detail::sliderShowsAndAnnouncesValueText},
        {.name = "a range, a toggle and Ctrl+A pass over a heading row, also in a windowed table",
         .run = detail::selectionPassesOverHeading},
        {.name = "Ctrl+A and a range cover every data row of a windowed table, never a heading it never realized",
         .run = detail::selectAllPassesOverUnrealizedHeading},
        {.name = "Ctrl+A covers only the rows left once a windowed table falls below its threshold",
         .run = detail::selectAllAfterWindowEnds},
        {.name = "a Ctrl-click and Space keep the selected keys whose rows a windowed table released",
         .run = detail::toggleKeepsReleasedSelection},
        {.name = "Shift+Down ranges from an anchor whose row a windowed table released",
         .run = detail::keyboardRangeFromReleasedAnchor},
        {.name = "Shift with an arrow passes over a heading row, also in a windowed table",
         .run = detail::shiftArrowPassesOverHeading},
        {.name = "a click and a Ctrl-click on a summary row select nothing", .run = detail::clickPassesOverSummary},
        {.name = "over a source, a range and Ctrl+A go to onSelectRange as view rows",
         .run = detail::rangeOverSourceGoesToHost},
        {.name = "table: a highlighted row carries a mark of its own", .run = detail::highlightMarksItsRow},
        {.name = "table: a column's unit is in its header's text and name", .run = detail::headerShowsItsUnit},
        {.name = "Shift with an arrow and no anchor ranges from the row it leaves",
         .run = detail::rangeWithoutAnchorStartsAtCurrent},
        {.name = "a read-only check box, slider and segmented select take no change",
         .run = detail::readOnlyControlsTakeNoChange},
        {.name = "an image is one stop whose keys go through its regions, and an end leaves the key to its container",
         .run = detail::imageRegionKeys},
        {.name = "a searched select lists the options that match, by group", .run = detail::selectSearchesItsOptions},
        {.name = "a select the server searches reports the text and keeps what was chosen",
         .run = detail::selectSearchesOnTheServer},
        {.name = "a select of several options reports them in the order chosen", .run = detail::selectChoosesSeveral},
    }};
    return cases;
}

}  // namespace morph::ui::testing
