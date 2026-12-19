// SPDX-License-Identifier: Apache-2.0
//
// Kept measures: a frame nothing changed for measures no widget, and no change leaves a stale measure behind.

#include <catch2/catch_test_macros.hpp>
#include <core/tui/Rect.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <string>
#include <utility>
#include <vector>

#include "tui/container_widgets.hpp"
#include "tui/display_widgets.hpp"
#include "tui/field_widgets.hpp"
#include "tui/leaf_widgets.hpp"
#include "tui/list_widgets.hpp"
#include "tui/region_widgets.hpp"
#include "tui/table_widget.hpp"
#include "tui/widget.hpp"
#include "tui_harness.hpp"

namespace ui = morph::ui;
using core::tui::Size;
using morph::tui::detail::BusyImpl;
using morph::tui::detail::Context;
using morph::tui::detail::GridImpl;
using morph::tui::detail::ImageImpl;
using morph::tui::detail::MenuButtonImpl;
using morph::tui::detail::PanelImpl;
using morph::tui::detail::PopoverImpl;
using morph::tui::detail::StackImpl;
using morph::tui::detail::TableImpl;
using morph::tui::detail::TextImpl;
using morph::tui::detail::TextInputImpl;
using morph::tui::detail::WidgetBase;
using morph::tui::testing::Harness;
using morph::tui::testing::ResizableOutput;
using morph::tui::testing::staleMeasures;

namespace {

/// A widget that counts how often it is measured.
class Probe final : public morph::tui::detail::TuiWidget<ui::SpacerWidget> {
public:
    explicit Probe(Context& context) : TuiWidget{context} { adopt(morph::tui::detail::makeView(*this)); }
    void touch() const { refresh(); }
    [[nodiscard]] int take() const noexcept { return std::exchange(_measures, 0); }

protected:
    [[nodiscard]] Size measureNatural() const override {
        ++_measures;
        return {.width = 12, .height = 1};
    }
    [[nodiscard]] int measureContentMinimum() const override {
        ++_measures;
        return 0;
    }

private:
    mutable int _measures = 0;
};

/// 50 panels of 9 probes in a column: 500 widgets, with the column's spinner beside them.
struct Screenful {
    explicit Screenful(Harness& harness) : root{harness.make<StackImpl>(nullptr, ui::Axis::Vertical)} {
        busy = harness.make<BusyImpl>(root.get());
        busy->setLabel("working");
        busy->setActive(true);
        for (int panel = 0; panel < 50; ++panel) {
            panels.push_back(harness.make<PanelImpl>(root.get()));
            for (int leaf = 0; leaf < 9; ++leaf) {
                probes.push_back(harness.make<Probe>(panels.back().get()));
            }
        }
    }
    /// How many probes were measured since the last call, and how often in all.
    [[nodiscard]] std::pair<int, int> take() const {
        std::pair<int, int> out{0, 0};
        for (auto const& probe : probes) {
            int const measures = probe->take();
            out.first += measures > 0 ? 1 : 0;
            out.second += measures;
        }
        return out;
    }
    std::unique_ptr<StackImpl> root;
    std::unique_ptr<BusyImpl> busy;
    std::vector<std::unique_ptr<PanelImpl>> panels;
    std::vector<std::unique_ptr<Probe>> probes;
};

/// What one change does to @p widget: the widget's size is measured and kept, @p change runs, and the size read next
/// is the changed one. The size must change, or the case would pass with nothing dropped.
void changes(Harness& harness, WidgetBase const& widget, std::function<void()> const& change) {
    static_cast<void>(harness.drawOnly());
    Size const before = widget.naturalSize();
    change();
    Size const kept = widget.naturalSize();
    CHECK(staleMeasures(harness.context()) == 0);
    CHECK(kept == widget.naturalSize());
    CHECK(kept != before);
}

}  // namespace

// Mutation: make `WidgetBase::naturalSize` measure every time (450 probes are measured), or have the spinner's frame
// drop the kept measures.
TEST_CASE("tui measure: a spinner's frame on a screen of 500 widgets measures none of them", "[tui][measure]") {
    Harness harness{120, 40};
    Screenful const screen{harness};
    static_cast<void>(harness.drawOnly());
    CHECK(screen.take().first == 450);
    for (int frame = 0; frame < 3; ++frame) {
        ++harness.context().animationFrame;
        harness.context().screen->invalidate();
        auto const rows = harness.drawOnly();
        CHECK(rows.at(0).ends_with(" working"));
        CHECK(screen.take() == std::pair{0, 0});
    }
}

// Mutation: drop the kept content minimum, or ask a child's `measureNatural` in a container.
TEST_CASE("tui measure: a frame after one widget changed measures each widget once", "[tui][measure]") {
    Harness harness{120, 40};
    Screenful const screen{harness};
    static_cast<void>(harness.drawOnly());
    static_cast<void>(screen.take());
    screen.probes.front()->touch();
    static_cast<void>(harness.drawOnly());
    auto const [measured, calls] = screen.take();
    CHECK(measured == 450);
    CHECK(calls == 2 * 450);  // its size and its content minimum
}

// Mutation, each section: take the `refresh` or `sizesChanged` out of the setter it drives.
TEST_CASE("tui measure: whatever changes a natural size drops the kept one", "[tui][measure]") {
    auto output = std::make_unique<ResizableOutput>(Size{.width = 40, .height = 20});
    auto* const terminal = output.get();
    Harness harness{std::move(output)};
    auto const root = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);

    SECTION("a property") {
        auto const text = harness.make<TextImpl>(root.get());
        text->setText("a");
        changes(harness, *root, [&] { text->setText("a longer text"); });
        auto const input = harness.make<TextInputImpl>(root.get(), ui::TextInputMode::SingleLine);
        changes(harness, *root, [&] { input->setDescription("under it"); });
    }
    SECTION("a slider's value text") {
        auto const slider = harness.make<morph::tui::detail::SliderImpl>(root.get());
        changes(harness, *root, [&] { slider->setValueText("a text longer than the number"); });
    }
    SECTION("content that arrives later") {
        auto const image = harness.make<ImageImpl>(root.get());
        image->setAlt("scan");
        image->setRegions({ui::ImageRegion{.id = "a", .label = "A"}, ui::ImageRegion{.id = "b", .label = "B"}});
        changes(harness, *root, [&] { image->setSource({.state = ui::ImageSource::State::Ready}); });
        changes(harness, *root,
                [&] { image->setSource({.state = ui::ImageSource::State::Failed, .reason = "not found"}); });
    }
    SECTION("the name a control with no label draws") {
        auto const menu = harness.make<MenuButtonImpl>(root.get());
        changes(harness, *root, [&] { menu->setAccessibleName("Open the menu"); });
    }
    SECTION("a child added, removed and moved") {
        auto const grid = harness.make<GridImpl>(root.get());
        grid->setColumns(2);
        std::vector<std::unique_ptr<TextImpl>> cells;
        for (char const* const text : {"a", "b\nb", "c\nc"}) {
            cells.push_back(harness.make<TextImpl>(grid.get()));
            cells.back()->setText(text);
        }
        // Rows {a, bb} and {cc}: four lines. Moved, {bb, cc} and {a}: three.
        changes(harness, *root, [&] { grid->moveChild(*cells.front(), 2); });
        std::unique_ptr<TextImpl> added;
        changes(harness, *root, [&] {
            added = harness.make<TextImpl>(root.get());
            added->setText("added");
        });
        changes(harness, *root, [&] { added.reset(); });
        changes(harness, *root, [&] { cells.pop_back(); });
    }
    SECTION("visibility, its own and its container's") {
        auto const text = harness.make<TextImpl>(root.get());
        text->setText("text");
        changes(harness, *root, [&] { text->setVisible(false); });
        auto const panel = harness.make<PanelImpl>(root.get());
        auto const inside = harness.make<TextImpl>(panel.get());
        inside->setText("inside");
        panel->setCollapsible(true);
        changes(harness, *root, [&] { panel->setCollapsed(true); });
        auto const popover = harness.make<PopoverImpl>(root.get());
        auto const held = harness.make<TextImpl>(popover.get());
        held->setText("held");
        popover->setOpen(false);
        changes(harness, *root, [&] { popover->setOpen(true); });
    }
    SECTION("layout hints") {
        auto const text = harness.make<TextImpl>(root.get());
        text->setText("text");
        changes(harness, *root, [&] { text->setLayout(ui::LayoutHints{.height = ui::Sizing::fixed(5)}); });
    }
    SECTION("typed text") {
        auto const input = harness.make<TextInputImpl>(root.get(), ui::TextInputMode::Multiline);
        harness.focus(*input);
        changes(harness, *root, [&] {
            for (int line = 0; line < 4; ++line) {
                static_cast<void>(harness.key(core::tui::KeyCode::Enter));
            }
        });
    }
    SECTION("the terminal's size, through the width a wrapping row is drawn at") {
        auto const row = harness.make<StackImpl>(root.get(), ui::Axis::Horizontal);
        row->setWrap(true);
        std::vector<std::unique_ptr<TextImpl>> words;
        for (int word = 0; word < 4; ++word) {
            words.push_back(harness.make<TextImpl>(row.get()));
            words.back()->setText("a word");
        }
        changes(harness, *root, [&] {
            terminal->resize({.width = 10, .height = 20});
            static_cast<void>(harness.send(core::tui::ResizeEvent{.columns = 10, .rows = 20}));
            static_cast<void>(harness.drawOnly());
        });
    }
    SECTION("what a table tells its rows while it draws, with no repaint asked for") {
        auto const row = harness.make<StackImpl>(root.get(), ui::Axis::Horizontal);
        auto const tall = harness.make<TextImpl>(row.get());
        tall->setText("a\nb\nc");
        auto const low = harness.make<TextImpl>(row.get());
        low->setText("d");
        changes(harness, *root, [&] { row->setColumnLayout({8, 8}, 1, {}); });
        // Lifted, the tall cell adds nothing to its row's height.
        changes(harness, *root, [&] { tall->setLifted(true); });
        tall->setLifted(false);
        changes(harness, *root, [&] { row->setCellSlots({{.x = 0, .width = 0}, {.x = 2, .width = 30}}); });
    }
    SECTION("a table's rows and columns") {
        auto const table = harness.make<TableImpl>(root.get());
        table->setColumns({ui::TableColumn{.label = "One"}});
        auto const row = harness.make<StackImpl>(table.get(), ui::Axis::Horizontal);
        auto const cell = harness.make<TextImpl>(row.get());
        cell->setText("cell");
        changes(harness, *root, [&] { cell->setText("a wider cell\nof two lines"); });
        // The widths the table hands its rows as it draws reach the row's own size.
        changes(harness, *row, [&] {
            table->setColumns({ui::TableColumn{.label = "A label wider than the cell is"}});
            static_cast<void>(harness.drawOnly());
        });
    }
}
