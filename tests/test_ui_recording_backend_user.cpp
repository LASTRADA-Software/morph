// SPDX-License-Identifier: Apache-2.0

// The recording backend's user: what it does to a widget nobody can reach, and what a table selects under clicks and
// keys, against the selection model a table documents.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/tree.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_test_support.hpp"

namespace {

namespace ui = morph::ui;
using morph::testing::intKey;
using ui::testing::RecordingBackend;

// The selection of a `Multiple` table whose rows are keyed 1 and up, as the table's documentation gives it.
struct Model {
    std::vector<std::int64_t> picked;
    std::optional<std::int64_t> anchor;
    std::optional<std::int64_t> current;

    [[nodiscard]] std::int64_t start(std::int64_t row) const { return anchor.value_or(row); }
    void range(std::int64_t row) {
        std::int64_t const from = start(row);
        picked.clear();
        for (std::int64_t at = std::min(from, row); at <= std::max(from, row); ++at) {
            picked.push_back(at);
        }
        current = row;
    }
    void toggle(std::int64_t row) {
        if (auto const found = std::ranges::find(picked, row); found != picked.end()) {
            picked.erase(found);
        } else {
            picked.push_back(row);
        }
        anchor = row;
        current = row;
    }
    void only(std::int64_t row) {
        picked = {row};
        anchor = row;
        current = row;
    }
};

struct Table {
    RecordingBackend backend;
    std::unique_ptr<ui::TableWidget> table = backend.createTable(nullptr);
    std::vector<std::unique_ptr<ui::StackWidget>> rows;
    std::vector<std::int64_t> reported;
    std::optional<ui::SelectionChange> change;
    int tableId = backend.idOf(*table);

    explicit Table(std::int64_t count) {
        table->setSelectionMode(ui::SelectionMode::Multiple);
        for (std::int64_t at = 1; at <= count; ++at) {
            rows.push_back(backend.createStack(table.get(), ui::Axis::Horizontal));
            table->setRowKey(*rows.back(), intKey(at));
        }
        table->setOnSelectionChange([this](std::vector<ui::Key> const& keys, ui::SelectionChange how) {
            reported.clear();
            for (ui::Key const& key : keys) {
                reported.push_back(std::get<std::int64_t>(key));
            }
            change = how;
        });
    }
};

std::vector<std::int64_t> sorted(std::vector<std::int64_t> keys) {
    std::ranges::sort(keys);
    return keys;
}

}  // namespace

// Mutation: in `FakeTable::clicked`, leave the anchor where it was on a toggle; the range that follows starts
// elsewhere.
TEST_CASE("recording backend: clicks on a table select what the selection model says", "[ui][backend][selection]") {
    std::uint32_t const seed = GENERATE(1U, 2U, 3U, 4U, 5U, 6U);
    CAPTURE(seed);
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same steps on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::int64_t count) {
        return static_cast<std::int64_t>(random() % static_cast<std::uint32_t>(count));
    };
    constexpr std::int64_t kRows = 7;
    Table shown{kRows};
    Model model{.picked = {}, .anchor = {}, .current = {}};
    for (int step = 0; step < 200; ++step) {
        std::int64_t const row = 1 + below(kRows);
        switch (below(6)) {
            case 0:
                shown.backend.clickRow(shown.tableId, intKey(row));
                model.only(row);
                CHECK(shown.change == ui::SelectionChange::Replace);
                break;
            case 1:
                shown.backend.ctrlClickRow(shown.tableId, intKey(row));
                model.toggle(row);
                CHECK(shown.change == ui::SelectionChange::Extend);
                break;
            case 2:
                shown.backend.clickRow(shown.tableId, intKey(row), ui::RowClick::Range);
                model.range(row);
                CHECK(shown.change == ui::SelectionChange::Replace);
                break;
            case 3: {
                // Up and Down move the current row and select nothing; with Shift they stretch the range to it.
                bool const down = below(2) == 0;
                bool const stretch = below(2) == 0;
                if (stretch && !model.anchor) {
                    model.anchor = model.current;
                }
                std::int64_t const next =
                    std::clamp(model.current.value_or(0) + (down ? 1 : -1), std::int64_t{1}, kRows);
                model.current = model.current ? next : 1;
                CHECK(
                    shown.backend.press(shown.tableId, std::string{stretch ? "Shift+" : ""} + (down ? "Down" : "Up")));
                if (stretch) {
                    model.range(*model.current);
                }
                break;
            }
            case 4:
                CHECK(shown.backend.press(shown.tableId, "Space"));
                if (model.current) {
                    model.toggle(*model.current);
                }
                break;
            default: {
                bool const every = model.picked.size() == static_cast<std::size_t>(kRows);
                CHECK(shown.backend.press(shown.tableId, "Ctrl+A"));
                model.picked.clear();
                for (std::int64_t at = 1; !every && at <= kRows; ++at) {
                    model.picked.push_back(at);
                }
                break;
            }
        }
        INFO(step);
        REQUIRE(sorted(shown.reported) == sorted(model.picked));
    }
}

namespace {

// Each of the user's helpers, on a widget that takes it, and how often what the widget was given ran.
struct Gesture {
    std::string_view name;
    std::function<std::unique_ptr<ui::Widget>(RecordingBackend&, ui::ContainerWidget*, int&)> make;
    std::function<void(RecordingBackend&, int)> act;
    // Makes it read-only, or not; none for a widget that is never.
    std::function<void(ui::Widget&, bool)> lock;
};

template <typename Kind>
void locked(ui::Widget& widget, bool readonly) {
    dynamic_cast<Kind&>(widget).setReadOnly(readonly);
}

template <typename Make, typename Prepare>
auto made(Make make, Prepare prepare) {
    return [make, prepare](RecordingBackend& backend, ui::ContainerWidget* parent,
                           int& calls) -> std::unique_ptr<ui::Widget> {
        auto widget = make(backend, parent);
        prepare(*widget, calls);
        return widget;
    };
}

std::vector<ui::MenuEntry> entries() {
    ui::MenuEntry off{.label = "off"};
    off.enabled = false;
    ui::MenuEntry line;
    line.separator = true;
    ui::MenuEntry heading{.label = "heading"};
    heading.heading = true;
    ui::MenuEntry more{.label = "more"};
    more.items = {ui::MenuEntry{.label = "inner"}, off};
    ui::MenuEntry shut = more;
    shut.label = "shut";
    shut.enabled = false;
    return {ui::MenuEntry{.label = "go"}, off, line, heading, more, shut};
}

std::vector<Gesture> gestures() {
    using Backend = RecordingBackend;
    std::vector<Gesture> out;
    out.push_back({.name = "click",
                   .make = made([](Backend& it, ui::ContainerWidget* in) { return it.createButton(in); },
                                [](ui::ButtonWidget& it, int& calls) { it.setOnClick([&calls] { ++calls; }); }),
                   .act = [](Backend& it, int at) { it.click(at); }});
    out.push_back(
        {.name = "edit",
         .make = made([](Backend& it,
                         ui::ContainerWidget* in) { return it.createTextInput(in, ui::TextInputMode::SingleLine); },
                      [](ui::TextInputWidget& it, int& calls) { it.setOnChange([&calls](auto const&) { ++calls; }); }),
         .act = [](Backend& it, int at) { it.edit(at, "a"); },
         .lock = locked<ui::TextInputWidget>});
    out.push_back(
        {.name = "toggle",
         .make = made([](Backend& it, ui::ContainerWidget* in) { return it.createCheckbox(in); },
                      [](ui::CheckboxWidget& it, int& calls) { it.setOnToggle([&calls](bool) { ++calls; }); }),
         .act = [](Backend& it, int at) { it.toggle(at); },
         .lock = locked<ui::CheckboxWidget>});
    auto const select = [](Backend& it, ui::ContainerWidget* in) {
        return it.createSelect(in, ui::SelectStyle::Dropdown);
    };
    auto const options = [](ui::SelectWidget& it, int& calls) {
        it.setOptions({{.key = intKey(1), .label = "One"}, {.key = intKey(2), .label = "Two"}});
        it.setOnSelect([&calls](ui::Key const&) { ++calls; });
        it.setOnOpen([&calls] { ++calls; });
    };
    out.push_back({.name = "choose",
                   .make = made(select, options),
                   .act = [](Backend& it, int at) { it.choose(at, intKey(2)); },
                   .lock = locked<ui::SelectWidget>});
    out.push_back({.name = "open",
                   .make = made(select, options),
                   .act = [](Backend& it, int at) { it.open(at); },
                   .lock = locked<ui::SelectWidget>});
    auto const menu =
        made([](Backend& it, ui::ContainerWidget* in) { return it.createMenu(in, ui::MenuStyle::Button); },
             [](ui::MenuWidget& it, int& calls) {
                 it.setItems(entries());
                 it.setOnActivate([&calls](std::vector<std::size_t> const&) { ++calls; });
             });
    out.push_back(
        {.name = "chooseMenuEntry", .make = menu, .act = [](Backend& it, int at) { it.chooseMenuEntry(at, {4, 0}); }});
    out.push_back({.name = "chooseIndex", .make = menu, .act = [](Backend& it, int at) { it.chooseIndex(at, 0); }});
    auto const slider = made([](Backend& it, ui::ContainerWidget* in) { return it.createSlider(in); },
                             [](ui::SliderWidget& it, int& calls) {
                                 it.setRange(0, 10, 1);
                                 it.setValue(3);
                                 it.setOnChange([&calls](std::int64_t) { ++calls; });
                             });
    out.push_back({.name = "slide",
                   .make = slider,
                   .act = [](Backend& it, int at) { it.slide(at, 5); },
                   .lock = locked<ui::SliderWidget>});
    out.push_back({.name = "dragSlider",
                   .make = slider,
                   .act = [](Backend& it, int at) { it.dragSlider(at, 6); },
                   .lock = locked<ui::SliderWidget>});
    auto const tree = made([](Backend& it, ui::ContainerWidget* in) { return it.createTree(in); },
                           [](ui::TreeWidget& it, int& calls) {
                               it.setRows({ui::TreeRow{.key = intKey(1), .depth = 0, .hasChildren = true}});
                               it.setOnSelect([&calls](ui::Key const&) { ++calls; });
                               it.setOnToggle([&calls](ui::Key const&, bool) { ++calls; });
                           });
    out.push_back(
        {.name = "pressTreeRow", .make = tree, .act = [](Backend& it, int at) { it.pressTreeRow(at, intKey(1)); }});
    out.push_back(
        {.name = "toggleTreeRow", .make = tree, .act = [](Backend& it, int at) { it.toggleTreeRow(at, intKey(1)); }});
    return out;
}

}  // namespace

// Mutation: in `RecordingBackend::open`, open a select nobody can reach.
TEST_CASE("recording backend: a user does nothing to a widget that is hidden, disabled, shut away or read-only",
          "[ui][backend]") {
    for (Gesture const& gesture : gestures()) {
        INFO(gesture.name);
        RecordingBackend backend;
        auto panel = backend.createPanel(nullptr);
        int calls = 0;
        auto widget = gesture.make(backend, panel.get(), calls);
        int const at = backend.idOf(*widget);
        auto const runs = [&] {
            calls = 0;
            gesture.act(backend, at);
            return calls > 0;
        };
        widget->setVisible(false);
        CHECK_FALSE(runs());
        widget->setVisible(true);
        widget->setEnabled(false);
        CHECK_FALSE(runs());
        widget->setEnabled(true);
        panel->setEnabled(false);
        CHECK_FALSE(runs());
        panel->setEnabled(true);
        panel->setCollapsed(true);
        CHECK_FALSE(runs());
        panel->setCollapsed(false);
        if (gesture.lock) {
            gesture.lock(*widget, true);
            CHECK_FALSE(runs());
            gesture.lock(*widget, false);
        }
        CHECK(runs());
    }
}

// Mutation: in `chooseMenuEntry`, run an entry that opens a submenu.
TEST_CASE("recording backend: a menu's path runs an enabled entry without a submenu, and nothing else",
          "[ui][backend][menu]") {
    RecordingBackend backend;
    auto menu = backend.createMenu(nullptr, ui::MenuStyle::Button);
    menu->setItems(entries());
    std::vector<std::vector<std::size_t>> chosen;
    menu->setOnActivate([&chosen](std::vector<std::size_t> path) { chosen.push_back(std::move(path)); });
    int const at = backend.idOf(*menu);
    for (std::vector<std::size_t> const& path : std::vector<std::vector<std::size_t>>{
             {}, {0}, {1}, {2}, {3}, {4}, {4, 0}, {4, 1}, {4, 2}, {5, 0}, {6}, {0, 0}}) {
        backend.chooseMenuEntry(at, path);
    }
    CHECK(chosen == std::vector<std::vector<std::size_t>>{{0}, {4, 0}});
}
