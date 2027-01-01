// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Rect.hpp>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/view.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "tui/container_widgets.hpp"
#include "tui/field_widgets.hpp"
#include "tui/leaf_widgets.hpp"
#include "tui/list_widgets.hpp"
#include "tui_harness.hpp"

namespace ui = morph::ui;
using core::tui::EventResult;
using core::tui::KeyCode;
using morph::tui::detail::BusyImpl;
using morph::tui::detail::ButtonImpl;
using morph::tui::detail::DialogImpl;
using morph::tui::detail::Direction;
using morph::tui::detail::DropdownSelectImpl;
using morph::tui::detail::FilePickerImpl;
using morph::tui::detail::moveFocus;
using morph::tui::detail::PanelImpl;
using morph::tui::detail::ScrollImpl;
using morph::tui::detail::SliderImpl;
using morph::tui::detail::StackImpl;
using morph::tui::detail::TextImpl;
using morph::tui::detail::TextInputImpl;
using morph::tui::detail::WidgetBase;
using morph::tui::testing::Harness;
using morph::tui::testing::ResizableOutput;
using Rows = std::vector<std::string>;

namespace {

/// A column with a "Behind" button, and a dialog titled "Confirm" holding the given buttons.
struct Scene {
    explicit Scene(Harness& harness, std::vector<std::string> const& labels)
        : column{harness.make<StackImpl>(nullptr, ui::Axis::Vertical)},
          behind{harness.make<ButtonImpl>(column.get())},
          dialog{harness.make<DialogImpl>(column.get())},
          body{harness.make<StackImpl>(dialog.get(), ui::Axis::Vertical)} {
        behind->setLabel("Behind");
        dialog->setTitle("Confirm");
        for (auto const& label : labels) {
            buttons.push_back(harness.make<ButtonImpl>(body.get()));
            buttons.back()->setLabel(label);
        }
    }
    ~Scene() { buttons.clear(); }
    Scene(Scene const&) = delete;
    Scene& operator=(Scene const&) = delete;
    Scene(Scene&&) = delete;
    Scene& operator=(Scene&&) = delete;

    /// Destroys the dialog as the mount does: its content first.
    void destroyDialog() {
        buttons.clear();
        body.reset();
        dialog.reset();
    }

    /// Destroys everything, children before parents.
    void destroyAll() {
        destroyDialog();
        behind.reset();
        column.reset();
    }

    std::unique_ptr<StackImpl> column;
    std::unique_ptr<ButtonImpl> behind;
    std::unique_ptr<DialogImpl> dialog;
    std::unique_ptr<StackImpl> body;
    std::vector<std::unique_ptr<ButtonImpl>> buttons;
};

/// A left-button press on a 0-based viewport cell, with no release.
core::tui::MouseEvent pressAt(core::tui::Point cell) {
    return core::tui::MouseEvent{
        .type = core::tui::MouseEvent::Type::Press, .button = 0, .x = cell.x + 1, .y = cell.y + 1};
}

/// Esc, as the terminal reports it.
core::tui::InputEvent escape() { return core::tui::test::specialKey(KeyCode::Escape, core::tui::Modifier::None); }

/// Where @p widget was drawn in the last frame.
core::tui::Rect drawnAt(ui::Widget const& widget) { return WidgetBase::of(widget).view().screenBounds(); }

/// A cell of what a button given @p area draws: its label starts at the left edge.
core::tui::Point labelIn(core::tui::Rect area) {
    return {.x = area.x + std::min(area.width / 2, 2), .y = area.y + (area.height / 2)};
}

}  // namespace

TEST_CASE("tui dialog: an open dialog is a centred box over the tree, and takes the focus", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {}};
    auto const text = harness.make<TextImpl>(scene.body.get());
    text->setText("Sure?");
    scene.buttons.push_back(harness.make<ButtonImpl>(scene.body.get()));
    scene.buttons.back()->setLabel("OK");
    scene.dialog->setOpen(true);
    CHECK(harness.draw() == Rows{"[ Behind ]", "", "", "         ┌─Confirm─┐", "         │ Sure?   │",
                                 "         │ [ OK ]  │", "         └─────────┘"});
    CHECK(harness.focused(*scene.buttons.back()));
    scene.buttons.clear();
}

// Control: ignore setSheet in the overlay (the box stays centred at its content's size, and a press on its top row
// dismisses nothing), or draw the footer after the content (the OK row is not the last one inside).
TEST_CASE("tui dialog: a sheet fills the screen, its footer at the bottom, and its dismiss control dismisses",
          "[tui][dialog]") {
    Harness harness{30, 7};
    Scene scene{harness, {}};
    auto const text = harness.make<TextImpl>(scene.body.get());
    text->setText("Sign?");
    auto const ok = harness.make<ButtonImpl>(&scene.dialog->footer());
    ok->setLabel("OK");
    int dismissed = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    scene.dialog->setSheet(true);
    scene.dialog->setDismissLabel("Cancel");
    scene.dialog->setOpen(true);
    Rows const rows = harness.draw();
    REQUIRE(rows.size() == 7);
    CHECK(rows.front() == "┌─[Cancel]─Confirm───────────┐");
    CHECK(rows.at(1) == "│ Sign?                      │");
    CHECK(rows.at(5) == "│                     [ OK ] │");
    CHECK(rows.back() == "└────────────────────────────┘");
    // A press inside the box but off the control does nothing; a click on it dismisses once, and closes the sheet.
    static_cast<void>(harness.click({.x = 20, .y = 0}));
    CHECK(dismissed == 0);
    static_cast<void>(harness.click({.x = 4, .y = 0}));
    CHECK(dismissed == 1);
    CHECK_FALSE(scene.dialog->isOpen());
    // Turned off, the dialog is centred at its content's size again.
    scene.dialog->setSheet(false);
    scene.dialog->setOpen(true);
    CHECK(harness.draw().front().starts_with("[ Behind ]"));
}

// Control: ignore setHeadNote, setFooterNote or setCloseButton in the overlay (the note or the control is missing from
// the box, or a press on the control dismisses nothing), or let a sheet draw the control too.
TEST_CASE("tui dialog: a head note and a close control end the title's row, a footer note takes the last row",
          "[tui][dialog]") {
    Harness harness{30, 9};
    Scene scene{harness, {}};
    auto const text = harness.make<TextImpl>(scene.body.get());
    text->setText("Sure?");
    int dismissed = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    scene.dialog->setHeadNote("3 of 9");
    scene.dialog->setFooterNote("Saved just now");
    scene.dialog->setCloseButton(true);
    scene.dialog->setDismissLabel("Done");
    scene.dialog->setOpen(true);
    Rows const rows = harness.draw();
    REQUIRE(rows.size() >= 6);
    CHECK(rows.at(2) == "  ┌─Confirm─3 of 9─[Done]─┐");
    CHECK(rows.at(3) == "  │ Sure?                 │");
    CHECK(rows.at(4) == "  │ Saved just now        │");
    CHECK(rows.at(5) == "  └───────────────────────┘");
    // A press on the note does nothing; one on the control dismisses once and closes the box.
    static_cast<void>(harness.click({.x = 14, .y = 2}));
    CHECK(dismissed == 0);
    static_cast<void>(harness.click({.x = 21, .y = 2}));
    CHECK(dismissed == 1);
    CHECK_FALSE(scene.dialog->isOpen());
    // A sheet's head holds its own control, so the close control is not drawn beside it.
    scene.dialog->setSheet(true);
    scene.dialog->setOpen(true);
    CHECK(harness.draw().front().find("[Done]") == harness.draw().front().rfind("[Done]"));
}

TEST_CASE("tui dialog: Esc anywhere inside calls onDismiss", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int dismissed = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    scene.dialog->setOpen(true);
    static_cast<void>(harness.key(KeyCode::Escape));
    CHECK(dismissed == 1);
}

// Mutation: count the box as open until the focus has left it (the field being edited commits as it loses the focus).
TEST_CASE("tui dialog: Esc closes over a field without committing it", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene const scene{harness, {"OK"}};
    auto const field = harness.make<TextInputImpl>(scene.body.get(), ui::TextInputMode::SingleLine);
    std::vector<std::string> commits;
    field->setOnCommit([&](std::string text) { commits.push_back(std::move(text)); });
    int dismissed = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    harness.focus(*field);
    static_cast<void>(harness.type("ab"));
    static_cast<void>(harness.key(KeyCode::Escape));
    static_cast<void>(harness.draw());
    CHECK(dismissed == 1);
    CHECK(commits.empty());
}

TEST_CASE("tui dialog: Tab stays inside the open dialog", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK", "Cancel"}};
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    CHECK(harness.focused(*scene.buttons.at(0)));
    moveFocus(harness.context(), Direction::Forward);
    CHECK(harness.focused(*scene.buttons.at(1)));
    moveFocus(harness.context(), Direction::Forward);
    CHECK(harness.focused(*scene.buttons.at(0)));
    moveFocus(harness.context(), Direction::Backward);
    CHECK(harness.focused(*scene.buttons.at(1)));
}

TEST_CASE("tui dialog: closing hands the focus back to where it was", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    harness.focus(*scene.behind);
    scene.dialog->setOpen(true);
    CHECK(harness.focused(*scene.buttons.at(0)));
    scene.dialog->setOpen(false);
    CHECK(harness.focused(*scene.behind));
    CHECK(harness.draw() == Rows{"[ Behind ]"});
}

// The mount's order: a Dialog's content is destroyed before `setOpen(false)`, and destroying the focused button
// clears the screen's focus on the way.
TEST_CASE("tui dialog: closing after its content is gone still hands the focus back", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    harness.focus(*scene.behind);
    scene.dialog->setOpen(true);
    REQUIRE(harness.focused(*scene.buttons.at(0)));
    scene.buttons.clear();
    REQUIRE(harness.screen().focusedComponent() == nullptr);
    scene.dialog->setOpen(false);
    CHECK(harness.focused(*scene.behind));
}

TEST_CASE("tui dialog: a click behind an open dialog does nothing", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int behindClicks = 0;
    scene.behind->setOnClick([&] { ++behindClicks; });
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click({.x = 2, .y = 0}));
    CHECK(behindClicks == 0);
}

TEST_CASE("tui busy: spins while active, one frame per animation step", "[tui][busy]") {
    Harness harness{20, 1};
    auto const busy = harness.make<BusyImpl>(nullptr);
    busy->setLabel("Loading");
    CHECK(harness.draw().empty());
    busy->setActive(true);
    CHECK(harness.context().activeBusy == 1);
    CHECK(harness.draw() == Rows{"| Loading"});
    ++harness.context().animationFrame;
    CHECK(harness.draw() == Rows{"/ Loading"});
    busy->setActive(false);
    CHECK(harness.context().activeBusy == 0);
}

TEST_CASE("tui slider: Left and Right move by step, Home and End to the ends", "[tui][slider]") {
    Harness harness{24, 1};
    auto const slider = harness.make<SliderImpl>(nullptr);
    std::vector<std::int64_t> changes;
    slider->setRange(0, 100, 10);
    slider->setValue(50);
    slider->setOnChange([&](std::int64_t value) { changes.push_back(value); });
    CHECK(harness.draw() == Rows{"[=========|---------] 50"});
    harness.focus(*slider);
    static_cast<void>(harness.key(KeyCode::Right));
    CHECK(changes == std::vector<std::int64_t>{60});
    CHECK(harness.draw() == Rows{"[==========|--------] 60"});
    static_cast<void>(harness.key(KeyCode::Home));
    CHECK(harness.draw() == Rows{"[|-------------------] 0"});
    static_cast<void>(harness.key(KeyCode::Left));
    CHECK(changes == std::vector<std::int64_t>{60, 0});
}

TEST_CASE("tui dialog: a new dialog is closed, and a closed one shows nothing and takes no input",
          "[tui][dialog][gating]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int dismissed = 0;
    int clicks = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    scene.buttons.at(0)->setOnClick([&] { ++clicks; });
    CHECK_FALSE(scene.dialog->isOpen());

    auto const closedChecks = [&] {
        CHECK(harness.draw() == Rows{"[ Behind ]"});
        // Esc reaching the frame, whether bubbling up from a child the test focused or sent to it directly.
        harness.focus(*scene.buttons.at(0));
        CHECK(harness.key(KeyCode::Enter) == EventResult::Ignored);
        CHECK(harness.key(KeyCode::Escape) == EventResult::Ignored);
        CHECK(scene.dialog->host().onEvent(escape()) == EventResult::Ignored);
        CHECK(dismissed == 0);
        CHECK(clicks == 0);
    };
    SECTION("never opened") { closedChecks(); }
    SECTION("opened and closed again") {
        scene.dialog->setOpen(true);
        static_cast<void>(harness.draw());
        scene.dialog->setOpen(false);
        closedChecks();
    }
}

TEST_CASE("tui dialog: a disabled dialog takes no Esc, and its children no input", "[tui][dialog][gating]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int dismissed = 0;
    int clicks = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    scene.buttons.at(0)->setOnClick([&] { ++clicks; });
    scene.dialog->setOpen(true);
    REQUIRE(harness.focused(*scene.buttons.at(0)));
    scene.dialog->setEnabled(false);
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.key(KeyCode::Escape));
    CHECK(dismissed == 0);
    CHECK(clicks == 0);
    scene.dialog->setEnabled(true);
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.key(KeyCode::Escape));
    CHECK(dismissed == 1);
    CHECK(clicks == 1);
}

TEST_CASE("tui dialog: a widget behind an open dialog takes no key even while focused", "[tui][dialog][gating]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int behindClicks = 0;
    scene.behind->setOnClick([&] { ++behindClicks; });
    scene.dialog->setOpen(true);
    harness.focus(*scene.behind);
    CHECK(harness.key(KeyCode::Enter) == EventResult::Ignored);
    CHECK(behindClicks == 0);
    scene.dialog->setOpen(false);
    harness.focus(*scene.behind);
    CHECK(harness.key(KeyCode::Enter) == EventResult::Handled);
    CHECK(behindClicks == 1);
}

TEST_CASE("tui dialog: an empty dialog focuses its frame, which takes Esc", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {}};
    int dismissed = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    harness.focus(*scene.behind);
    scene.dialog->setOpen(true);
    CHECK(harness.screen().focusedComponent() == &scene.dialog->host());
    moveFocus(harness.context(), Direction::Forward);
    CHECK(harness.screen().focusedComponent() == &scene.dialog->host());
    CHECK(harness.key(KeyCode::Escape) == EventResult::Handled);
    CHECK(dismissed == 1);
    scene.dialog->setOpen(false);
    CHECK(harness.focused(*scene.behind));
}

TEST_CASE("tui dialog: Tab inside a dialog follows the order moveChild gives", "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK", "Cancel"}};
    scene.body->moveChild(*scene.buttons.at(1), 0);
    scene.dialog->setOpen(true);
    CHECK(harness.draw().at(4).contains("[ Cancel ]"));
    CHECK(harness.focused(*scene.buttons.at(1)));
    moveFocus(harness.context(), Direction::Forward);
    CHECK(harness.focused(*scene.buttons.at(0)));
    moveFocus(harness.context(), Direction::Forward);
    CHECK(harness.focused(*scene.buttons.at(1)));
}

TEST_CASE("tui dialog: onDismiss may destroy the dialog or the whole view", "[tui][dialog][lifetime]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    bool const everything = GENERATE(false, true);
    int dismissed = 0;
    // The count goes up after the destruction, so a handler destroyed while it runs reads a freed capture.
    scene.dialog->setOnDismiss([&] {
        if (everything) {
            scene.destroyAll();
        } else {
            scene.destroyDialog();
        }
        ++dismissed;
    });
    harness.focus(*scene.behind);
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    CHECK(harness.key(KeyCode::Escape) == EventResult::Handled);
    CHECK(dismissed == 1);
    if (everything) {
        CHECK(harness.screen().focusedComponent() == nullptr);
        CHECK(harness.draw().empty());
    } else {
        CHECK(harness.focused(*scene.behind));
        CHECK(harness.draw() == Rows{"[ Behind ]"});
    }
    CHECK(harness.context().openDialogs.empty());
    static_cast<void>(harness.key(KeyCode::Escape));
    CHECK(dismissed == 1);
}

TEST_CASE("tui dialog: no onDismiss runs after the dialog was destroyed", "[tui][dialog][lifetime]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int dismissed = 0;
    scene.dialog->setOnDismiss([&] { ++dismissed; });
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    auto const target = labelIn(drawnAt(*scene.buttons.at(0)));
    scene.destroyDialog();
    CHECK(harness.context().openDialogs.empty());
    static_cast<void>(harness.key(KeyCode::Escape));
    static_cast<void>(harness.click(target));
    CHECK(dismissed == 0);
    CHECK(harness.draw() == Rows{"[ Behind ]"});
}

TEST_CASE("tui slider: onChange may destroy its own slider, and none runs after destruction",
          "[tui][slider][lifetime]") {
    Harness harness{24, 1};
    auto slider = harness.make<SliderImpl>(nullptr);
    std::vector<std::int64_t> changes;
    slider->setRange(0, 10, 1);
    slider->setOnChange([&](std::int64_t value) {
        slider.reset();
        changes.push_back(value);
    });
    static_cast<void>(harness.draw());
    harness.focus(*slider);
    CHECK(harness.key(KeyCode::Right) == EventResult::Handled);
    CHECK(changes == std::vector<std::int64_t>{1});
    CHECK(slider == nullptr);
    static_cast<void>(harness.key(KeyCode::Right));
    CHECK(changes == std::vector<std::int64_t>{1});
    CHECK(harness.draw().empty());
}

TEST_CASE("tui slider: no setter calls onChange, and moves stay inside the range", "[tui][slider]") {
    Harness harness{30, 1};
    auto const slider = harness.make<SliderImpl>(nullptr);
    std::vector<std::int64_t> changes;
    slider->setOnChange([&](std::int64_t value) { changes.push_back(value); });
    slider->setRange(0, 10, 3);
    slider->setValue(20);
    CHECK(slider->probeText() == "10");
    slider->setRange(0, 5, 3);
    CHECK(slider->probeText() == "5");
    CHECK(changes.empty());

    harness.focus(*slider);
    static_cast<void>(harness.key(KeyCode::Right));
    CHECK(changes.empty());  // already at the end
    static_cast<void>(harness.key(KeyCode::Left));
    static_cast<void>(harness.key(KeyCode::Left));
    static_cast<void>(harness.key(KeyCode::Left));
    CHECK(changes == std::vector<std::int64_t>{2, 0});
    static_cast<void>(harness.key(KeyCode::End));
    CHECK(changes == std::vector<std::int64_t>{2, 0, 5});

    constexpr auto lowest = std::numeric_limits<std::int64_t>::min();
    constexpr auto highest = std::numeric_limits<std::int64_t>::max();
    slider->setRange(lowest, highest, highest);
    slider->setValue(highest - 1);
    changes.clear();
    static_cast<void>(harness.key(KeyCode::Right));
    static_cast<void>(harness.key(KeyCode::Left));
    static_cast<void>(harness.key(KeyCode::Left));
    static_cast<void>(harness.key(KeyCode::Left));
    CHECK(changes == std::vector<std::int64_t>{highest, 0, -highest, lowest});
    CHECK(harness.draw().front().starts_with("[|---"));
}

TEST_CASE("tui busy: an active busy stops counting once destroyed, and counts once however often activated",
          "[tui][busy]") {
    Harness harness{20, 1};
    auto busy = harness.make<BusyImpl>(nullptr);
    busy->setActive(true);
    busy->setActive(true);
    CHECK(harness.context().activeBusy == 1);
    busy.reset();
    CHECK(harness.context().activeBusy == 0);
}

TEST_CASE("tui dialog: a press on the dialog's frame, or behind the dialog, ends a press whose release never came",
          "[tui][dialog][press]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int behindClicks = 0;
    scene.behind->setOnClick([&] { ++behindClicks; });
    static_cast<void>(harness.draw());
    CHECK(harness.send(pressAt({.x = 1, .y = 0})) == EventResult::Handled);
    REQUIRE(harness.context().pressed == &WidgetBase::of(*scene.behind));
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    auto const frame = scene.dialog->host().screenBounds();
    REQUIRE_FALSE(frame.empty());
    SECTION("on the frame's border") {
        CHECK(harness.send(pressAt({.x = frame.x, .y = frame.y})) == EventResult::Handled);
    }
    SECTION("behind the dialog") { CHECK(harness.send(pressAt({.x = 0, .y = 9})) == EventResult::Handled); }
    CHECK(harness.context().pressed == nullptr);
    scene.dialog->setOpen(false);
    static_cast<void>(harness.draw());
    static_cast<void>(harness.send(
        core::tui::MouseEvent{.type = core::tui::MouseEvent::Type::Release, .button = 0, .x = 2, .y = 1}));
    CHECK(behindClicks == 0);
}

TEST_CASE("tui dialog: a reopened dialog takes no click at its old places until it is drawn again",
          "[tui][dialog][drawn]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    int clicks = 0;
    scene.buttons.at(0)->setOnClick([&] { ++clicks; });
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    auto const old = labelIn(drawnAt(*scene.buttons.at(0)));
    auto const shifted = [&] {
        auto added = harness.make<TextImpl>(scene.body.get());
        added->setText("Moved down");
        scene.body->moveChild(*added, 0);
        return added;
    };
    std::unique_ptr<TextImpl> note;
    SECTION("closed and opened again") {
        scene.dialog->setOpen(false);
        note = shifted();
        scene.dialog->setOpen(true);
    }
    SECTION("hidden for a frame and shown again") {
        scene.dialog->setVisible(false);
        CHECK(harness.draw() == Rows{"[ Behind ]"});
        note = shifted();
        scene.dialog->setVisible(true);
    }
    static_cast<void>(harness.click(old));
    CHECK(clicks == 0);
    static_cast<void>(harness.draw());
    auto const now = labelIn(drawnAt(*scene.buttons.at(0)));
    REQUIRE(now.y == old.y + 1);
    static_cast<void>(harness.click(now));
    CHECK(clicks == 1);
}

// The buttons are the dialog's own children, so their views lie right under its frame: a stale place inside the
// frame is reached by the pointer only when nothing between keeps it out.
TEST_CASE("tui dialog: a child squeezed out of the dialog keeps no drawn bounds", "[tui][dialog][drawn]") {
    auto output = std::make_unique<ResizableOutput>(core::tui::Size{.width = 30, .height = 6});
    auto& terminal = *output;
    Harness harness{std::move(output)};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const dialog = harness.make<DialogImpl>(column.get());
    std::vector<std::unique_ptr<ButtonImpl>> buttons;
    for (auto const* const label : {"A", "B", "C"}) {
        buttons.push_back(harness.make<ButtonImpl>(dialog.get()));
        buttons.back()->setLabel(label);
    }
    int clicks = 0;
    buttons.back()->setOnClick([&] { ++clicks; });
    dialog->setOpen(true);
    static_cast<void>(harness.draw());
    auto const old = labelIn(drawnAt(*buttons.back()));

    terminal.resize({.width = 30, .height = 4});
    static_cast<void>(harness.send(core::tui::ResizeEvent{.columns = 30, .rows = 4}));
    static_cast<void>(harness.draw());
    REQUIRE(dialog->host().screenBounds().contains(old.x, old.y));
    CHECK(drawnAt(*buttons.back()).empty());
    static_cast<void>(harness.click(old));
    CHECK(clicks == 0);
    buttons.clear();
}

// Mutation: leave the wheel or the keys out of `OverlayCore::frameEvent`, hold the content's views in the frame
// instead of the body, or let `OverlayCore::scrolls` answer false.
TEST_CASE("tui dialog: content taller than the box scrolls between the description and the footer",
          "[tui][dialog][scroll]") {
    Harness harness{30, 9};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const dialog = harness.make<DialogImpl>(column.get());
    dialog->setTitle("Terms");
    dialog->setDescription("Read this");
    auto const ok = harness.make<ButtonImpl>(&dialog->footer());
    ok->setLabel("OK");
    ok->setEnabled(false);
    auto const text = harness.make<TextImpl>(dialog.get());
    text->setText("one\ntwo\nthree\nfour\nfive\nsix");
    int dismissed = 0;
    dialog->setOnDismiss([&] { ++dismissed; });
    dialog->setOpen(true);
    Rows const top{"        ┌─Terms─────┐", "        │ Read this │", "        │───────────│",
                   "        │ one       │", "        │ two       │", "        │ three     │",
                   "        │ four      │", "        │    [ OK ] │", "        └───────────┘"};
    CHECK(harness.draw() == top);

    // Nothing inside takes the focus, so the box holds it and the keys move the text.
    static_cast<void>(harness.key(KeyCode::Down));
    Rows moved = top;
    moved.at(3) = "        │ two       │";
    moved.at(4) = "        │ three     │";
    moved.at(5) = "        │ four      │";
    moved.at(6) = "        │ five      │";
    CHECK(harness.draw() == moved);
    static_cast<void>(harness.key(KeyCode::Home));
    CHECK(harness.draw() == top);

    // So does the wheel, over the text and over the title, and no further than the end.
    auto const wheel = [&](int row) {
        static_cast<void>(harness.send(
            core::tui::MouseEvent{.type = core::tui::MouseEvent::Type::ScrollDown, .button = 0, .x = 14, .y = row}));
    };
    wheel(5);
    CHECK(harness.draw() == moved);
    wheel(1);
    wheel(1);
    Rows end = top;
    end.at(3) = "        │ three     │";
    end.at(4) = "        │ four      │";
    end.at(5) = "        │ five      │";
    end.at(6) = "        │ six       │";
    CHECK(harness.draw() == end);

    // A press on the content's first row is not one on the title's.
    dialog->setCloseButton(true);
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click({.x = 19, .y = 3}));
    CHECK(dismissed == 0);
    static_cast<void>(harness.key(KeyCode::Escape));
    CHECK(dismissed == 1);
}

// Mutation: drop the scroll's share from `OverlayCore::scrolls`.
TEST_CASE("tui dialog: a scroll that ends the content gives up rows itself, and what stands over it stays",
          "[tui][dialog][scroll]") {
    Harness harness{30, 7};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const dialog = harness.make<DialogImpl>(column.get());
    auto const head = harness.make<TextImpl>(dialog.get());
    head->setText("Pick one");
    auto const scroll = harness.make<ScrollImpl>(dialog.get(), ui::Axis::Vertical);
    auto const text = harness.make<TextImpl>(scroll.get());
    text->setText("a\nb\nc\nd\ne\nf");
    dialog->setOpen(true);
    static_cast<void>(harness.draw());
    static_cast<void>(harness.key(KeyCode::End));
    CHECK(harness.draw() == Rows{"         ┌──────────┐", "         │ Pick one │", "         │ c        │",
                                 "         │ d        │", "         │ e        │", "         │ f        │",
                                 "         └──────────┘"});
}

TEST_CASE("tui dialog: a root hidden for a frame takes no click at its old places until it is drawn again",
          "[tui][drawn]") {
    Harness harness{30, 4};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const button = harness.make<ButtonImpl>(column.get());
    button->setLabel("OK");
    int clicks = 0;
    button->setOnClick([&] { ++clicks; });
    static_cast<void>(harness.draw());
    auto const old = labelIn(drawnAt(*button));
    column->setVisible(false);
    CHECK(harness.draw().empty());
    auto const note = harness.make<TextImpl>(column.get());
    note->setText("Moved down");
    column->moveChild(*note, 0);
    column->setVisible(true);
    static_cast<void>(harness.click(old));
    CHECK(clicks == 0);
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click(labelIn(drawnAt(*button))));
    CHECK(clicks == 1);
}

TEST_CASE("tui dialog: closing closes an open dropdown list inside it", "[tui][dialog][popup]") {
    Harness harness{30, 10};
    Scene scene{harness, {}};
    auto const select = harness.make<DropdownSelectImpl>(scene.body.get());
    select->setOptions(
        {{.key = ui::Key{std::int64_t{1}}, .label = "Red"}, {.key = ui::Key{std::int64_t{2}}, .label = "Green"}});
    int chosen = 0;
    select->setOnSelect([&](ui::Key const&) { ++chosen; });
    harness.focus(*scene.behind);
    scene.dialog->setOpen(true);
    static_cast<void>(harness.draw());
    REQUIRE(harness.focused(*select));
    static_cast<void>(harness.key(KeyCode::Enter));
    REQUIRE(select->isOpen());
    scene.dialog->setOpen(false);
    CHECK_FALSE(select->isOpen());
    CHECK(harness.context().popups.empty());
    CHECK(harness.focused(*scene.behind));
    CHECK(harness.draw() == Rows{"[ Behind ]"});
    CHECK(chosen == 0);
}

namespace {

/// What a commit handler destroys while opening a dialog moves the focus off a field behind it.
enum class Victim : std::uint8_t { FirstButton, Dialog, Everything };

}  // namespace

TEST_CASE("tui dialog: a handler run by the focus leaving for an opening dialog may destroy what it opens",
          "[tui][dialog][lifetime]") {
    auto const victim = GENERATE(Victim::FirstButton, Victim::Dialog, Victim::Everything);
    Harness harness{30, 10};
    Scene scene{harness, {"OK", "Cancel"}};
    auto picker = harness.make<FilePickerImpl>(scene.column.get(), ui::FilePickerMode::Save);
    int picked = 0;
    picker->setOnPicked([&](std::string const& /*path*/) {
        ++picked;
        if (victim == Victim::FirstButton) {
            scene.buttons.at(0).reset();
            return;
        }
        if (victim == Victim::Dialog) {
            scene.destroyDialog();
            return;
        }
        picker.reset();
        scene.destroyAll();
    });
    static_cast<void>(harness.draw());
    harness.focus(*picker);
    static_cast<void>(harness.type("/p"));
    scene.dialog->setOpen(true);
    CHECK(picked == 1);
    // A dialog destroyed while it opens hands the focus back as any dialog does when it goes.
    if (victim == Victim::FirstButton) {
        CHECK(harness.focused(*scene.buttons.at(1)));
    } else if (victim == Victim::Dialog) {
        CHECK(harness.focused(*picker));
    } else {
        CHECK(harness.screen().focusedComponent() == nullptr);
    }
    static_cast<void>(harness.draw());
    static_cast<void>(harness.key(KeyCode::Escape));
    CHECK(picked == 1);
}

TEST_CASE(
    "tui dialog: closing after the widget it would hand the focus back to is gone focuses nothing when nothing "
    "else can take it",
    "[tui][dialog][lifetime]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    harness.focus(*scene.behind);
    scene.dialog->setOpen(true);
    scene.behind.reset();
    scene.dialog->setOpen(false);
    CHECK(harness.screen().focusedComponent() == nullptr);
    CHECK(harness.draw().empty());
}

TEST_CASE("tui dialog: a dialog inside a closed one shows nothing until that one opens, then lies on top",
          "[tui][dialog][nested]") {
    Harness harness{30, 10};
    Scene scene{harness, {"Outer"}};
    // The mount's order: the outer dialog's content, the inner dialog among it, is complete before the outer
    // dialog opens.
    auto inner = harness.make<DialogImpl>(scene.body.get());
    inner->setTitle("Inner");
    auto const innerButton = harness.make<ButtonImpl>(inner.get());
    innerButton->setLabel("In");
    int innerDismissed = 0;
    int outerDismissed = 0;
    inner->setOnDismiss([&] { ++innerDismissed; });
    scene.dialog->setOnDismiss([&] { ++outerDismissed; });
    harness.focus(*scene.behind);
    inner->setOpen(true);
    CHECK(harness.focused(*scene.behind));
    CHECK(harness.draw() == Rows{"[ Behind ]"});

    scene.dialog->setOpen(true);
    CHECK(harness.focused(*innerButton));
    auto const rows = harness.draw();
    CHECK(rows.at(3).contains("Inner"));
    CHECK(rows.at(4).contains("[ In ]"));
    moveFocus(harness.context(), Direction::Forward);
    CHECK(harness.focused(*innerButton));

    static_cast<void>(harness.key(KeyCode::Escape));
    CHECK(innerDismissed == 1);
    CHECK(outerDismissed == 0);
    inner->setOpen(false);
    CHECK(harness.focused(*scene.buttons.at(0)));
    scene.dialog->setOpen(false);
    CHECK(harness.focused(*scene.behind));
    inner->setOpen(false);
}

TEST_CASE("tui dialog: a dialog closing under another open one hands the focus into the one on top",
          "[tui][dialog][nested]") {
    Harness harness{30, 10};
    Scene lower{harness, {"Low"}};
    auto upper = harness.make<DialogImpl>(lower.column.get());
    auto upperButton = harness.make<ButtonImpl>(upper.get());
    upperButton->setLabel("Up");
    harness.focus(*lower.behind);
    lower.dialog->setOpen(true);
    upper->setOpen(true);
    REQUIRE(harness.focused(*upperButton));
    // The upper dialog's content goes, which clears the focus, and the lower dialog closes before anything else.
    upperButton.reset();
    REQUIRE(harness.screen().focusedComponent() == nullptr);
    lower.dialog->setOpen(false);
    CHECK(harness.screen().focusedComponent() == &upper->host());
    // The widget it would hand the focus back to is inside the closed lower dialog: the first focusable widget of
    // the roots takes it instead.
    upper->setOpen(false);
    CHECK(harness.focused(*lower.behind));
}

TEST_CASE(
    "tui dialog: closing after the widget it would hand the focus back to is gone focuses the first one there is",
    "[tui][dialog][lifetime]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    auto const other = harness.make<ButtonImpl>(scene.column.get());
    other->setLabel("Other");
    harness.focus(*scene.behind);
    scene.dialog->setOpen(true);
    scene.behind.reset();
    scene.dialog->setOpen(false);
    CHECK(harness.focused(*other));
}

TEST_CASE("tui dialog: a dialog opened over an open dropdown list hands the focus back to the select",
          "[tui][dialog][popup]") {
    Harness harness{30, 10};
    Scene scene{harness, {"OK"}};
    auto const select = harness.make<DropdownSelectImpl>(scene.column.get());
    select->setOptions(
        {{.key = ui::Key{std::int64_t{1}}, .label = "Red"}, {.key = ui::Key{std::int64_t{2}}, .label = "Green"}});
    static_cast<void>(harness.draw());
    harness.focus(*select);
    static_cast<void>(harness.key(KeyCode::Enter));
    REQUIRE(select->isOpen());
    scene.dialog->setOpen(true);
    CHECK_FALSE(select->isOpen());
    CHECK(harness.focused(*scene.buttons.at(0)));
    scene.dialog->setOpen(false);
    CHECK(harness.focused(*select));
}

TEST_CASE("tui dialog: an open dialog hidden hands the focus back, and takes it again once shown",
          "[tui][dialog][gating]") {
    Harness harness{30, 10};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const first = harness.make<ButtonImpl>(column.get());
    first->setLabel("First");
    auto const behind = harness.make<ButtonImpl>(column.get());
    behind->setLabel("Behind");
    auto const holder = harness.make<PanelImpl>(column.get());
    holder->setCollapsible(true);
    auto const dialog = harness.make<DialogImpl>(holder.get());
    auto ok = harness.make<ButtonImpl>(dialog.get());
    ok->setLabel("OK");
    int behindClicks = 0;
    int okClicks = 0;
    behind->setOnClick([&] { ++behindClicks; });
    ok->setOnClick([&] { ++okClicks; });
    // The dialog itself hidden, the container around it hidden, or that container (a panel) collapsed.
    auto const hide = GENERATE(0, 1, 2);
    auto const setShown = [&](bool shown) {
        if (hide == 0) {
            dialog->setVisible(shown);
        } else if (hide == 1) {
            holder->setVisible(shown);
        } else {
            holder->setCollapsed(!shown);
        }
    };
    harness.focus(*behind);
    dialog->setOpen(true);
    REQUIRE(harness.focused(*ok));
    setShown(false);
    CHECK(harness.focused(*behind));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(behindClicks == 1);
    setShown(true);
    CHECK(harness.focused(*ok));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(okClicks == 1);
    CHECK(behindClicks == 1);
    dialog->setOpen(false);
    CHECK(harness.focused(*behind));
    ok.reset();
}

TEST_CASE("tui dialog: a dialog opened by the handler the focus leaving runs hands the focus back to that field",
          "[tui][dialog][lifetime]") {
    Harness harness{40, 12};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const first = harness.make<ButtonImpl>(column.get());
    first->setLabel("First");
    auto const picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Save);
    auto const dialog = harness.make<DialogImpl>(column.get());
    auto const ok = harness.make<ButtonImpl>(dialog.get());
    ok->setLabel("OK");
    auto const second = harness.make<DialogImpl>(column.get());
    auto const two = harness.make<ButtonImpl>(second.get());
    two->setLabel("Two");
    picker->setOnPicked([&](std::string const& /*path*/) { second->setOpen(true); });
    static_cast<void>(harness.draw());
    harness.focus(*picker);
    static_cast<void>(harness.type("/p"));
    dialog->setOpen(true);
    CHECK(harness.focused(*two));
    auto const lowerFirst = GENERATE(false, true);
    if (lowerFirst) {
        dialog->setOpen(false);
        CHECK(harness.focused(*two));
        second->setOpen(false);
    } else {
        second->setOpen(false);
        CHECK(harness.focused(*ok));
        dialog->setOpen(false);
    }
    CHECK(harness.focused(*picker));
}

TEST_CASE("tui busy: a hidden busy, or one inside a hidden container, does not count as spinning", "[tui][busy]") {
    Harness harness{20, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const busy = harness.make<BusyImpl>(column.get());
    busy->setActive(true);
    REQUIRE(harness.context().activeBusy == 1);
    busy->setVisible(false);
    CHECK(harness.context().activeBusy == 0);
    busy->setVisible(true);
    CHECK(harness.context().activeBusy == 1);
    column->setVisible(false);
    CHECK(harness.context().activeBusy == 0);
    static_cast<void>(harness.draw());
    CHECK(harness.context().activeBusy == 0);
    column->setVisible(true);
    CHECK(harness.context().activeBusy == 1);
    busy->setActive(false);
    CHECK(harness.context().activeBusy == 0);
}

TEST_CASE("tui busy: a busy inside a closed dialog does not count as spinning", "[tui][busy]") {
    Harness harness{20, 6};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const dialog = harness.make<DialogImpl>(column.get());
    auto const busy = harness.make<BusyImpl>(dialog.get());
    busy->setActive(true);
    CHECK(harness.context().activeBusy == 0);
    dialog->setOpen(true);
    CHECK(harness.context().activeBusy == 1);
    dialog->setOpen(false);
    CHECK(harness.context().activeBusy == 0);
}

namespace {

/// A move of the pointer, with the left button held, to a 0-based viewport cell.
core::tui::MouseEvent moveTo(core::tui::Point cell) {
    return core::tui::MouseEvent{
        .type = core::tui::MouseEvent::Type::Move, .button = 0, .x = cell.x + 1, .y = cell.y + 1};
}

/// A left-button release on a 0-based viewport cell.
core::tui::MouseEvent releaseAt(core::tui::Point cell) {
    return core::tui::MouseEvent{
        .type = core::tui::MouseEvent::Type::Release, .button = 0, .x = cell.x + 1, .y = cell.y + 1};
}

/// A slider 24 cells wide at column 2 of a row (behind the text "ab"), ranging 0..100 by 10.
struct SliderRow {
    explicit SliderRow(Harness& harness)
        : row{harness.make<StackImpl>(nullptr, ui::Axis::Horizontal)},
          text{harness.make<TextImpl>(row.get())},
          slider{harness.make<SliderImpl>(row.get())} {
        text->setText("ab");
        slider->setRange(0, 100, 10);
    }

    std::unique_ptr<StackImpl> row;
    std::unique_ptr<TextImpl> text;
    std::unique_ptr<SliderImpl> slider;
};

}  // namespace

// The track starts one cell into the slider, past its "[", so the slider's track cell n lies at viewport column 3 + n.
TEST_CASE("tui slider: a press on the track sets the value there, by step, and a drag follows it to either end",
          "[tui][slider][pointer]") {
    Harness harness{30, 1};
    SliderRow scene{harness};
    std::vector<std::int64_t> changes;
    scene.slider->setValue(50);
    scene.slider->setOnChange([&](std::int64_t value) { changes.push_back(value); });
    CHECK(harness.draw() == Rows{"ab[=========|---------] 50"});
    CHECK(harness.send(pressAt({.x = 3, .y = 0})) == EventResult::Handled);
    CHECK(harness.focused(*scene.slider));
    CHECK(changes == std::vector<std::int64_t>{0});
    CHECK(harness.draw() == Rows{"ab[|-------------------] 0"});
    static_cast<void>(harness.send(moveTo({.x = 3, .y = 0})));
    CHECK(changes == std::vector<std::int64_t>{0});  // no change, no report
    static_cast<void>(harness.send(moveTo({.x = 29, .y = 0})));
    CHECK(changes == std::vector<std::int64_t>{0, 100});
    static_cast<void>(harness.draw());
    static_cast<void>(harness.send(moveTo({.x = 0, .y = 0})));
    CHECK(changes == std::vector<std::int64_t>{0, 100, 0});
    static_cast<void>(harness.draw());
    // Track cell 9 of 20 lies at 47 of 100, which the step takes to 50.
    static_cast<void>(harness.send(moveTo({.x = 12, .y = 0})));
    CHECK(changes == std::vector<std::int64_t>{0, 100, 0, 50});
    static_cast<void>(harness.send(releaseAt({.x = 12, .y = 0})));
    static_cast<void>(harness.send(moveTo({.x = 29, .y = 0})));
    CHECK(changes == std::vector<std::int64_t>{0, 100, 0, 50});
    CHECK(scene.slider->probeText() == "50");
}

TEST_CASE("tui slider: a key step commits, and a drag commits once when the press ends", "[tui][slider][pointer]") {
    Harness harness{30, 1};
    SliderRow scene{harness};
    std::vector<std::int64_t> changes;
    std::vector<std::int64_t> commits;
    scene.slider->setValue(50);
    scene.slider->setOnChange([&changes](std::int64_t value) { changes.push_back(value); });
    scene.slider->setOnCommit([&commits](std::int64_t value) { commits.push_back(value); });
    static_cast<void>(harness.draw());
    harness.focus(*scene.slider);
    static_cast<void>(harness.key(KeyCode::Right));
    CHECK(changes == std::vector<std::int64_t>{60});
    CHECK(commits == std::vector<std::int64_t>{60});
    // A drag across two cells reports each change, and one commit when the release ends it.
    CHECK(harness.send(pressAt({.x = 3, .y = 0})) == EventResult::Handled);
    CHECK(changes == std::vector<std::int64_t>{60, 0});
    CHECK(commits == std::vector<std::int64_t>{60});
    static_cast<void>(harness.send(moveTo({.x = 12, .y = 0})));
    CHECK(changes == std::vector<std::int64_t>{60, 0, 50});
    CHECK(commits == std::vector<std::int64_t>{60});
    static_cast<void>(harness.send(releaseAt({.x = 12, .y = 0})));
    CHECK(commits == std::vector<std::int64_t>{60, 50});
}

TEST_CASE("tui slider: a press off the track moves nothing, and neither does its drag", "[tui][slider][pointer]") {
    Harness harness{30, 1};
    SliderRow scene{harness};
    std::vector<std::int64_t> changes;
    scene.slider->setValue(50);
    scene.slider->setOnChange([&](std::int64_t value) { changes.push_back(value); });
    CHECK(harness.draw() == Rows{"ab[=========|---------] 50"});
    CHECK(harness.send(pressAt({.x = 25, .y = 0})) == EventResult::Handled);  // on the label
    static_cast<void>(harness.send(moveTo({.x = 3, .y = 0})));
    static_cast<void>(harness.send(releaseAt({.x = 3, .y = 0})));
    CHECK(changes.empty());
}

TEST_CASE("tui slider: a slider the user cannot reach takes no press, and a drag stops once it cannot",
          "[tui][slider][pointer][gating]") {
    Harness harness{30, 1};
    SliderRow scene{harness};
    std::vector<std::int64_t> changes;
    scene.slider->setValue(50);
    scene.slider->setOnChange([&](std::int64_t value) { changes.push_back(value); });
    static_cast<void>(harness.draw());
    SECTION("disabled before the press") {
        scene.row->setEnabled(false);
        static_cast<void>(harness.send(pressAt({.x = 3, .y = 0})));
        static_cast<void>(harness.send(moveTo({.x = 29, .y = 0})));
        CHECK(changes.empty());
    }
    SECTION("disabled during the drag") {
        static_cast<void>(harness.send(pressAt({.x = 3, .y = 0})));
        REQUIRE(changes == std::vector<std::int64_t>{0});
        scene.row->setEnabled(false);
        static_cast<void>(harness.send(moveTo({.x = 29, .y = 0})));
        static_cast<void>(harness.send(releaseAt({.x = 29, .y = 0})));
        CHECK(changes == std::vector<std::int64_t>{0});
    }
}

TEST_CASE("tui slider: onChange may destroy its own slider in the middle of a drag",
          "[tui][slider][pointer][lifetime]") {
    Harness harness{30, 1};
    SliderRow scene{harness};
    std::vector<std::int64_t> changes;
    scene.slider->setValue(50);
    auto const onPress = GENERATE(false, true);
    scene.slider->setOnChange([&](std::int64_t value) {
        if (value == (onPress ? 0 : 100)) {
            scene.slider.reset();
        }
        changes.push_back(value);
    });
    static_cast<void>(harness.draw());
    static_cast<void>(harness.send(pressAt({.x = 3, .y = 0})));
    static_cast<void>(harness.send(moveTo({.x = 29, .y = 0})));
    static_cast<void>(harness.send(moveTo({.x = 3, .y = 0})));
    static_cast<void>(harness.send(releaseAt({.x = 3, .y = 0})));
    CHECK(scene.slider == nullptr);
    CHECK(changes == (onPress ? std::vector<std::int64_t>{0} : std::vector<std::int64_t>{0, 100}));
    CHECK(harness.draw() == Rows{"ab"});
}

TEST_CASE("tui slider: a handler run by the focus a press takes may destroy the slider pressed",
          "[tui][slider][pointer][lifetime]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Save);
    auto slider = harness.make<SliderImpl>(column.get());
    slider->setRange(0, 100, 10);
    slider->setValue(50);
    std::vector<std::int64_t> changes;
    slider->setOnChange([&](std::int64_t value) { changes.push_back(value); });
    picker->setOnPicked([&](std::string const& /*path*/) { slider.reset(); });
    static_cast<void>(harness.draw());
    harness.focus(*picker);
    static_cast<void>(harness.type("/p"));
    CHECK(harness.send(pressAt({.x = 1, .y = 1})) == EventResult::Handled);
    static_cast<void>(harness.send(moveTo({.x = 20, .y = 1})));
    static_cast<void>(harness.send(releaseAt({.x = 20, .y = 1})));
    CHECK(slider == nullptr);
    CHECK(changes.empty());
}

// Mutation: lay the footer out as the other children (left-aligned), or leave it where it was made (above content
// that mounted again after it).
TEST_CASE("tui dialog: the footer is the bottom row, right-aligned, and stays after content mounted again",
          "[tui][dialog]") {
    Harness harness{30, 10};
    Scene scene{harness, {}};
    auto text = harness.make<TextImpl>(scene.body.get());
    text->setText("A longer body");
    ui::ContainerWidget& footer = scene.dialog->footer();
    auto const save = harness.make<ButtonImpl>(&footer);
    save->setLabel("OK");
    scene.dialog->setOpen(true);
    CHECK(harness.draw() == Rows{"[ Behind ]", "", "", "      ┌─Confirm───────┐", "      │ A longer body │",
                                 "      │        [ OK ] │", "      └───────────────┘"});
    // The content goes and comes back, as it does when the dialog closes and opens again.
    text.reset();
    scene.body.reset();
    scene.body = harness.make<StackImpl>(scene.dialog.get(), ui::Axis::Vertical);
    text = harness.make<TextImpl>(scene.body.get());
    text->setText("Again");
    CHECK(&scene.dialog->footer() == &footer);
    CHECK(harness.draw() == Rows{"[ Behind ]", "", "", "         ┌─Confirm─┐", "         │ Again   │",
                                 "         │  [ OK ] │", "         └─────────┘"});
    text.reset();
}

// Mutation: reserve the footer's rows for a sheet only, which lays the footer out as the content's last child and
// gives it no row once the content is taller than the screen.
TEST_CASE("tui dialog: content taller than the screen gives up its rows, the footer keeps the bottom one",
          "[tui][dialog]") {
    Harness harness{30, 10};
    std::vector<std::string> labels;
    for (int at = 1; at <= 12; ++at) {
        labels.push_back(std::to_string(at));
    }
    Scene const scene{harness, labels};
    auto const ok = harness.make<ButtonImpl>(&scene.dialog->footer());
    ok->setLabel("OK");
    scene.dialog->setOpen(true);
    Rows const rows = harness.draw();
    REQUIRE(rows.size() >= 3);
    std::size_t bottom = rows.size() - 1;
    while (bottom > 0 && !rows.at(bottom).contains("└")) {
        --bottom;
    }
    REQUIRE(bottom > 0);
    CHECK(rows.at(bottom - 1).contains("[ OK ]"));
}

// Mutation: leave the content's areas where they start without a description (the first child overlaps the rule).
TEST_CASE("tui dialog: a description takes the first row inside the frame, a rule the second, then the content",
          "[tui][dialog]") {
    Harness harness{40, 12};
    Scene scene{harness, {}};
    scene.dialog->setDescription("Sign the results");
    auto const text = harness.make<TextImpl>(scene.body.get());
    text->setText("Sure?");
    scene.dialog->setOpen(true);
    Rows const rows = harness.draw();
    auto const at = [&rows](std::string_view needle) {
        for (std::size_t row = 0; row < rows.size(); ++row) {
            if (rows.at(row).contains(needle)) {
                return static_cast<int>(row);
            }
        }
        return -1;
    };
    int const title = at("Confirm");
    REQUIRE(title >= 0);
    CHECK(at("Sign the results") == title + 1);
    CHECK(rows.at(static_cast<std::size_t>(title) + 2).contains("──"));
    CHECK(at("Sure?") == title + 3);
    CHECK(scene.dialog->accessibleDescription() == "Sign the results");
}

// Mutation: drop the runs (the description row shows only the plain text), or read the runs' tone as none.
TEST_CASE("tui dialog: a description given as runs draws them on its row and reads as their characters",
          "[tui][dialog]") {
    Harness harness{50, 12};
    Scene scene{harness, {}};
    scene.dialog->setDescriptionSpans(
        {{.text = "Impurity B: "}, {.text = "0.21 %", .strong = true, .tone = ui::Tone::Err}});
    scene.dialog->setOpen(true);
    Rows const rows = harness.draw();
    std::size_t row = 0;
    while (row < rows.size() && !rows.at(row).contains("Impurity B: 0.21 %")) {
        ++row;
    }
    REQUIRE(row < rows.size());
    auto const column = static_cast<int>(rows.at(row).find("0.21"));
    auto const& buffer = harness.screen().renderedBuffer();
    CHECK(buffer.cellAt({.x = column, .y = static_cast<int>(row)})->style.bold);
    CHECK(buffer.cellAt({.x = column, .y = static_cast<int>(row)})->style.fg == harness.screen().theme().error.fg);
    CHECK(scene.dialog->accessibleDescription() == "Impurity B: 0.21 %");
}
