// SPDX-License-Identifier: Apache-2.0
//
// The region widgets (collapsible, splitter, drop zone, drawer) and the contract's later additions to every widget:
// field state, commit, chords, nested menus and several roots.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <core/tui/Screen.hpp>
#include <functional>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <vector>

#include "tui/container_widgets.hpp"
#include "tui/field_widgets.hpp"
#include "tui/leaf_widgets.hpp"
#include "tui/list_widgets.hpp"
#include "tui/region_widgets.hpp"
#include "tui_harness.hpp"

namespace ui = morph::ui;
using morph::tui::detail::ButtonImpl;
using morph::tui::detail::CheckboxImpl;
using morph::tui::detail::CollapsibleImpl;
using morph::tui::detail::DialogImpl;
using morph::tui::detail::DrawerImpl;
using morph::tui::detail::DropZoneImpl;
using morph::tui::detail::MenuImpl;
using morph::tui::detail::parsePastedPaths;
using morph::tui::detail::SplitterImpl;
using morph::tui::detail::StackImpl;
using morph::tui::detail::TextImpl;
using morph::tui::detail::TextInputImpl;
using morph::tui::detail::WidgetBase;
using morph::tui::testing::Harness;
using Rows = std::vector<std::string>;
using Paths = std::vector<std::string>;

namespace {

std::string report(int code, core::tui::Point cell, char final) {
    return "\x1b[<" + std::to_string(code) + ";" + std::to_string(cell.x + 1) + ";" + std::to_string(cell.y + 1) +
           final;
}

}  // namespace

// Mutation: let a closed collapsible's header act as its body does (the header's click is then lost).
TEST_CASE("tui collapsible: the title row holds the header; Enter on it opens and closes, and reports the request",
          "[tui][regions]") {
    Harness harness{30, 4};
    auto const section = harness.make<CollapsibleImpl>(nullptr);
    auto const header = harness.make<ButtonImpl>(section.get());
    auto const body = harness.make<TextImpl>(section.get());
    std::vector<bool> requests;
    section->setTitle("More");
    section->setHeader(*header);
    section->setOnToggle([&](bool open) { requests.push_back(open); });
    header->setLabel("Reset");
    body->setText("details");
    CHECK(harness.draw() == Rows{"▾ More [ Reset ]", "details"});
    harness.focus(*section);
    CHECK(harness.key(core::tui::KeyCode::Enter) == core::tui::EventResult::Handled);
    CHECK(requests == std::vector<bool>{false});
    CHECK(harness.draw() == Rows{"▸ More [ Reset ]"});
    CHECK(WidgetBase::of(*header).actionable());
    CHECK_FALSE(WidgetBase::of(*body).actionable());
    section->setOpen(true);  // a setter reports nothing
    CHECK(requests == std::vector<bool>{false});
    CHECK(harness.draw() == Rows{"▾ More [ Reset ]", "details"});
}

// Mutation: report the sizes on every move rather than on the release (onResize then runs per cell).
TEST_CASE("tui splitter: a handle dragged with the pointer moves, and the release reports every pane's size",
          "[tui][regions]") {
    Harness harness{21, 3};
    auto const splitter = harness.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const left = harness.make<TextImpl>(splitter.get());
    auto const right = harness.make<TextImpl>(splitter.get());
    std::vector<std::vector<int>> reports;
    left->setText("L");
    right->setText("R");
    splitter->setOnResize([&](std::vector<int> sizes) { reports.push_back(std::move(sizes)); });
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{10, 10});  // an equal share of 20 cells after the handle
    harness.sgr(report(0, {.x = 10, .y = 0}, 'M'));
    harness.sgr(report(32, {.x = 7, .y = 0}, 'M'));
    harness.sgr(report(32, {.x = 5, .y = 0}, 'M'));
    CHECK(reports.empty());
    harness.sgr(report(0, {.x = 5, .y = 0}, 'm'));
    REQUIRE(reports.size() == 1);
    CHECK(reports.front() == std::vector<int>{5, 15});
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{5, 15});
}

// Mutation: let the last pane keep its asked-for size (the sizes then leave cells unlaid).
TEST_CASE("tui splitter: sizes asked for are kept, the last pane taking the rest; a count off shares equally",
          "[tui][regions]") {
    Harness harness{31, 2};
    auto const splitter = harness.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const one = harness.make<TextImpl>(splitter.get());
    auto const two = harness.make<TextImpl>(splitter.get());
    auto const three = harness.make<TextImpl>(splitter.get());
    splitter->setSizes({4, 6, 1});
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{4, 6, 19});
    splitter->setSizes({4, 6});
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{9, 9, 11});
}

// Mutation: read Percent as Content in the splitter's placement (the first pane takes half the cells, not 28).
TEST_CASE("tui splitter: a percent pane is that share of the splitter, its handle included, at least one cell",
          "[tui][regions]") {
    Harness harness{101, 2};
    auto const splitter = harness.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const queue = harness.make<TextImpl>(splitter.get());
    auto const page = harness.make<TextImpl>(splitter.get());
    queue->setLayout({.width = ui::Sizing::percent(28)});
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{28, 72});
    queue->setLayout({.width = ui::Sizing::percent(1)});
    static_cast<void>(harness.draw());
    CHECK(splitter->extents().front() == 1);
    // A share of nothing is still a cell.
    Harness narrow{51, 2};
    auto const small = narrow.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const first = narrow.make<TextImpl>(small.get());
    auto const second = narrow.make<TextImpl>(small.get());
    first->setLayout({.width = ui::Sizing::percent(1)});
    static_cast<void>(narrow.draw());
    CHECK(small->extents() == std::vector<int>{1, 49});
    static_cast<void>(second);
    static_cast<void>(page);
}

// Mutation: leave the bounds out of SplitterImpl::layoutExtents or dragTo (the pane takes its share, and a drag passes
// the maximum).
TEST_CASE("tui splitter: a pane stays within its bounds, a drag included, and matching sizes still win",
          "[tui][regions]") {
    Harness harness{41, 2};
    auto const splitter = harness.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const left = harness.make<TextImpl>(splitter.get());
    auto const right = harness.make<TextImpl>(splitter.get());
    left->setLayout({.width = ui::Sizing::stretch(), .maxWidth = 10});
    right->setLayout({.width = ui::Sizing::stretch()});
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{10, 30});
    harness.sgr(report(0, {.x = 10, .y = 0}, 'M'));
    harness.sgr(report(32, {.x = 20, .y = 0}, 'M'));
    harness.sgr(report(0, {.x = 20, .y = 0}, 'm'));
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{10, 30});
    splitter->setSizes({6, 34});
    static_cast<void>(harness.draw());
    CHECK(splitter->extents() == std::vector<int>{6, 34});
}

// Mutation: split the pasted text at every space (a path with an escaped space is then cut in two).
TEST_CASE("tui drop zone: pasted paths, quoted, escaped or as file URIs", "[tui][regions]") {
    CHECK(parsePastedPaths("/a/b.csv") == Paths{"/a/b.csv"});
    CHECK(parsePastedPaths("'/a/my file.csv' \"/b/c.txt\"") == Paths{"/a/my file.csv", "/b/c.txt"});
    CHECK(parsePastedPaths("/a/my\\ file.csv\n/b.csv") == Paths{"/a/my file.csv", "/b.csv"});
    CHECK(parsePastedPaths("file:///tmp/x%20y.csv") == Paths{"/tmp/x y.csv"});
    CHECK(parsePastedPaths("file://localhost/tmp/z.csv") == Paths{"/tmp/z.csv"});
    CHECK(parsePastedPaths("  \n ").empty());
}

// Mutation: every backslash outside quotes taken as an escape (the `escapes` check in `parsePastedPaths`): the
// unquoted Windows path loses its separators, "C:Usersmedata.csv".
TEST_CASE("tui drop zone: a pasted Windows path keeps its backslashes", "[tui][regions]") {
    CHECK(parsePastedPaths("C:\\Users\\me\\data.csv") == Paths{"C:\\Users\\me\\data.csv"});
    CHECK(parsePastedPaths("\\\\server\\share\\a.csv d:\\b.csv") == Paths{"\\\\server\\share\\a.csv", "d:\\b.csv"});
    CHECK(parsePastedPaths("/a/b\\c.csv") == Paths{"/a/b\\c.csv"});  // a backslash escaping nothing is kept
    CHECK(parsePastedPaths("/a/my\\\\b.csv") == Paths{"/a/my\\b.csv"});
}

// Mutation: compare the extension with case (RUN.CSV is then refused).
TEST_CASE("tui drop zone: a paste while it has the focus is a drop it takes whole or refuses whole",
          "[tui][regions]") {
    Harness harness{30, 4};
    auto const zone = harness.make<DropZoneImpl>(nullptr);
    std::vector<Paths> drops;
    zone->setAccept({".csv"});
    zone->setOnDrop([&](Paths paths) { drops.push_back(std::move(paths)); });
    static_cast<void>(harness.draw());
    CHECK(harness.send(core::tui::PasteEvent{.text = "/in/a.csv"}) == core::tui::EventResult::Ignored);
    harness.focus(*zone);
    static_cast<void>(harness.send(core::tui::PasteEvent{.text = "/in/RUN.CSV"}));
    static_cast<void>(harness.send(core::tui::PasteEvent{.text = "/in/notes.txt"}));
    static_cast<void>(harness.send(core::tui::PasteEvent{.text = "/in/a.csv /in/b.csv"}));
    zone->setMultiple(true);
    static_cast<void>(harness.send(core::tui::PasteEvent{.text = "/in/a.csv /in/b.csv"}));
    CHECK(drops == std::vector<Paths>{{"/in/RUN.CSV"}, {"/in/a.csv", "/in/b.csv"}});
}

// Mutation: place a drawer as a dialog is placed (centred, not against its side).
TEST_CASE("tui drawer: its box stands against its side, the screen's whole height", "[tui][regions]") {
    Harness harness{40, 8};
    auto const root = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const drawer = harness.make<DrawerImpl>(root.get(), ui::Side::End);
    auto const inside = harness.make<TextImpl>(drawer.get());
    inside->setText("Filters");
    drawer->setTitle("Panel");
    drawer->setOpen(true);
    static_cast<void>(harness.draw());
    auto const bounds = drawer->host().screenBounds();
    CHECK(bounds.y == 0);
    CHECK(bounds.height == 8);
    CHECK(bounds.x + bounds.width == 40);
    CHECK(bounds.width < 40);
}

// Mutation: call onDismiss before closing (the handler then sees the dialog still open).
TEST_CASE("tui dialog: Esc closes the dialog before its onDismiss runs", "[tui][regions]") {
    Harness harness{40, 8};
    auto const root = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const dialog = harness.make<DialogImpl>(root.get());
    auto const inside = harness.make<ButtonImpl>(dialog.get());
    inside->setLabel("OK");
    std::optional<bool> openInHandler;
    dialog->setOnDismiss([&] { openInHandler = dialog->isOpen(); });
    dialog->setOpen(true);
    static_cast<void>(harness.draw());
    CHECK(harness.key(core::tui::KeyCode::Escape) == core::tui::EventResult::Handled);
    REQUIRE(openInHandler.has_value());
    CHECK_FALSE(*openInHandler);
    CHECK_FALSE(dialog->isOpen());
}

// Mutation: draw no marks (a required, invalid or stale field then looks like any other).
TEST_CASE("tui fields: required, errors and stale show as marks; the errors show on hover", "[tui][fields][state]") {
    Harness harness{20, 2};
    auto const box = harness.make<CheckboxImpl>(nullptr);
    box->setLabel("Agree");
    box->setRequired(true);
    CHECK(harness.draw() == Rows{"[ ] Agree          *"});
    box->setErrors({"must be ticked", "twice"});
    box->setStale(true);
    CHECK(harness.draw() == Rows{"[ ] Agree        *!~"});
    box->setTooltip("Terms");
    CHECK(WidgetBase::of(*box).hoverText() == "Terms\nmust be ticked\ntwice");
}

// Mutation: drop the read-only check from the checkbox (Space then toggles a read-only box).
TEST_CASE("tui fields: a read-only checkbox takes the focus and reports no toggle", "[tui][fields][state]") {
    Harness harness{20, 2};
    auto const box = harness.make<CheckboxImpl>(nullptr);
    std::vector<bool> toggles;
    box->setLabel("Agree");
    box->setOnToggle([&](bool checked) { toggles.push_back(checked); });
    box->setReadOnly(true);
    static_cast<void>(harness.draw());
    harness.focus(*box);
    CHECK(harness.focused(*box));
    static_cast<void>(harness.type(" "));
    CHECK(toggles.empty());
    box->setReadOnly(false);
    static_cast<void>(harness.type(" "));
    CHECK(toggles == std::vector<bool>{true});
}

// Mutation: commit after the submit (the order then reads submit, commit).
TEST_CASE("tui fields: Enter commits then submits; the focus leaving commits only after an edit",
          "[tui][fields][commit]") {
    Harness harness{30, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    auto const other = harness.make<ButtonImpl>(column.get());
    std::vector<std::string> events;
    field->setOnCommit([&](std::string const& text) { events.push_back("commit " + text); });
    field->setOnSubmit([&](std::string const& text) { events.push_back("submit " + text); });
    other->setLabel("Go");
    static_cast<void>(harness.draw());
    harness.focus(*field);
    static_cast<void>(harness.type("ab"));
    static_cast<void>(harness.key(core::tui::KeyCode::Enter));
    CHECK(events == std::vector<std::string>{"commit ab", "submit ab"});
    harness.focus(*other);  // no edit since the commit
    CHECK(events.size() == 2);
    harness.focus(*field);
    static_cast<void>(harness.type("c"));
    harness.focus(*other);
    CHECK(events == std::vector<std::string>{"commit ab", "submit ab", "commit abc"});
}

// Mutation: report the index within the level instead of the path (the submenu's entry then reads {0}).
TEST_CASE("tui menu: Right opens a submenu, Left goes back, and a choice reports its path", "[tui][lists][menu]") {
    Harness harness{30, 4};
    auto const menu = harness.make<MenuImpl>(nullptr);
    std::vector<std::vector<std::size_t>> chosen;
    menu->setItems(
        {ui::MenuEntry{.label = "Recent",
                       .items = {ui::MenuEntry{.label = "a.txt"}, ui::MenuEntry{.label = "b.txt", .enabled = false}}},
         ui::MenuEntry{.label = "Wrap", .keys = "Alt+Z", .checked = true}});
    menu->setOnActivate([&](std::vector<std::size_t> path) { chosen.push_back(std::move(path)); });
    CHECK(harness.draw() == Rows{"▶ Recent >", "  [x] Wrap  Alt+Z"});
    harness.focus(*menu);
    static_cast<void>(harness.key(core::tui::KeyCode::Right));
    CHECK(menu->level() == std::vector<std::size_t>{0});
    CHECK(harness.draw() == Rows{"▶ a.txt", "  b.txt"});
    static_cast<void>(harness.key(core::tui::KeyCode::Left));
    CHECK(menu->level().empty());
    static_cast<void>(harness.key(core::tui::KeyCode::Enter));  // Recent: opens
    menu->highlight(1);
    static_cast<void>(harness.key(core::tui::KeyCode::Enter));  // b.txt: disabled
    CHECK(chosen.empty());
    menu->highlight(0);
    static_cast<void>(harness.key(core::tui::KeyCode::Enter));
    CHECK(chosen == std::vector<std::vector<std::size_t>>{{0, 0}});
    CHECK(menu->level().empty());
}

// Mutation: try the button's own key before its chords (Enter then clicks it, and the chord never runs).
TEST_CASE("tui chords: a button's chord wins over its own key, and a key it does not declare clicks",
          "[tui][chords]") {
    Harness harness{30, 3};
    auto const button = harness.make<ButtonImpl>(nullptr);
    std::vector<std::string> chords;
    int clicks = 0;
    button->setLabel("Go");
    button->setOnClick([&] { ++clicks; });
    button->setKeys({"Enter", "F5"}, [&](std::string chord) { chords.push_back(std::move(chord)); });
    static_cast<void>(harness.draw());
    harness.focus(*button);
    CHECK(harness.key(core::tui::KeyCode::Enter) == core::tui::EventResult::Handled);
    CHECK(clicks == 0);
    CHECK(chords == std::vector<std::string>{"Enter"});
    CHECK(harness.key(core::tui::KeyCode::F5) == core::tui::EventResult::Handled);
    CHECK(chords == std::vector<std::string>{"Enter", "F5"});
    CHECK(harness.type(" ") == core::tui::EventResult::Handled);
    CHECK(clicks == 1);
}

// Mutation: try the field's own keys before its chords (Enter then submits, and the chord never runs).
TEST_CASE("tui chords: a field's chord wins over its own key, and a key no editing takes reaches the chord",
          "[tui][chords]") {
    Harness harness{30, 3};
    auto const field = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    std::vector<std::string> chords;
    field->setKeys({"Ctrl+S", "Enter"}, [&](std::string chord) { chords.push_back(std::move(chord)); });
    std::vector<std::string> submits;
    field->setOnSubmit([&](std::string text) { submits.push_back(std::move(text)); });
    static_cast<void>(harness.draw());
    harness.focus(*field);
    CHECK(harness.key(core::tui::KeyCode::Enter) == core::tui::EventResult::Handled);
    CHECK(submits.empty());
    CHECK(chords == std::vector<std::string>{"Enter"});
    CHECK(harness.send(core::tui::KeyEvent{.key = core::tui::keyCodeFromCodepoint(U's'),
                                           .modifiers = core::tui::Modifier::Ctrl,
                                           .codepoint = U's'}) == core::tui::EventResult::Handled);
    CHECK(chords == std::vector<std::string>{"Enter", "Ctrl+S"});
}

// Mutations: compare the chord's spelling with `Escape` (`Esc` commits before its handler); leave the field out of
// what Esc gives up (hiding it, or moving the focus, commits).
TEST_CASE("tui chords: Esc commits nothing that is typed, whatever its handler does to the field", "[tui][chords]") {
    std::string const spelled = GENERATE("Esc", "Escape");
    CAPTURE(spelled);
    Harness harness{30, 4};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    auto const other = harness.make<ButtonImpl>(column.get());
    std::vector<std::string> commits;
    field->setOnCommit([&](std::string text) { commits.push_back(std::move(text)); });
    int pressed = 0;
    std::function<void()> then = [] {};
    column->setKeys({spelled, "F5"}, [&](std::string const& chord) {
        ++pressed;
        if (chord == spelled) {
            then();
        }
    });
    static_cast<void>(harness.draw());
    harness.focus(*field);
    static_cast<void>(harness.type("ab"));
    SECTION("the field stays, and is committed by the next chord") {
        static_cast<void>(harness.key(core::tui::KeyCode::Escape));
        CHECK(pressed == 1);
        CHECK(commits.empty());
        static_cast<void>(harness.key(core::tui::KeyCode::F5));
        CHECK(commits == std::vector<std::string>{"ab"});
    }
    SECTION("the handler hides the field") {
        then = [&] { field->setVisible(false); };
        static_cast<void>(harness.key(core::tui::KeyCode::Escape));
        static_cast<void>(harness.draw());
        CHECK(pressed == 1);
        CHECK(commits.empty());
    }
    SECTION("the handler hides what the field is in") {
        then = [&] { column->setVisible(false); };
        static_cast<void>(harness.key(core::tui::KeyCode::Escape));
        static_cast<void>(harness.draw());
        CHECK(commits.empty());
    }
    SECTION("the handler moves the focus, and the field commits once it was back") {
        then = [&] { harness.focus(*other); };
        static_cast<void>(harness.key(core::tui::KeyCode::Escape));
        CHECK(commits.empty());
        harness.focus(*field);
        harness.focus(*other);
        CHECK(commits == std::vector<std::string>{"ab"});
    }
}

// Mutation: give every root the whole screen (the second root is then drawn over the first).
TEST_CASE("tui roots: several roots share the screen as a column, the last taking what is left", "[tui][roots]") {
    Harness harness{20, 5};
    auto const first = harness.make<TextImpl>(nullptr);
    auto const second = harness.make<TextImpl>(nullptr);
    first->setText("one");
    second->setText("two");
    CHECK(harness.draw() == Rows{"one", "two"});
    CHECK(WidgetBase::of(*second).view().screenBounds().height == 4);
}

// Mutations: round sizes instead of edges (the footer drifts a row), place a content-sized Bottom region from its top
// (the footer leaves the margin), skip the pan offset (the footer stays at column 5 after Right).
TEST_CASE("tui page: the sheet is drawn at the typewriter pitch in a frame, regions at their cells, and it pans",
          "[tui][regions][page]") {
    using morph::tui::detail::PageImpl;
    using morph::tui::detail::PageRegionImpl;
    Harness harness{30, 18};
    ui::PageGeometry const sheet{.width = ui::Mm{100}, .height = ui::Mm{60}, .margins = ui::PageMargins{ui::Mm{10}}};
    auto const page = harness.make<PageImpl>(nullptr, sheet);
    auto const window = harness.make<PageRegionImpl>(page.get(), ui::RegionGeometry{.anchor = ui::PageAnchor::Offset,
                                                                                    .x = ui::Mm{20},
                                                                                    .y = ui::Mm{15},
                                                                                    .width = ui::Mm{40},
                                                                                    .height = ui::Mm{15}});
    auto const footer = harness.make<PageRegionImpl>(page.get(), ui::RegionGeometry{.anchor = ui::PageAnchor::Bottom});
    auto const address = harness.make<TextImpl>(window.get());
    auto const foot = harness.make<TextImpl>(footer.get());
    address->setText("Address");
    foot->setText("foot");
    // 100 mm is 39 columns and 60 mm 14 rows; the frame adds a cell on each side.
    CHECK(WidgetBase::of(*page).naturalSize().width == 41);
    CHECK(WidgetBase::of(*page).naturalSize().height == 16);
    Rows rows = harness.draw();
    REQUIRE(rows.size() >= 14);
    CHECK(rows.at(0).starts_with("┌"));
    // The window: 20 mm is column 8, 15 mm is row 4, inside the frame's cell.
    // The frame's side is a three-byte character, so a byte offset is two more than its cell.
    CHECK(rows.at(5).find("Address") == 9 + 2);
    // The footer lies on the bottom margin: 50 mm is row 12, its one row is row 11, inside the frame's cell.
    CHECK(rows.at(12).find("foot") == 5 + 2);
    // The sheet is wider than the viewport: the page takes the focus and pans right.
    harness.focus(*page);
    CHECK(harness.focused(*page));
    for (int pan = 0; pan < 3; ++pan) {
        CHECK(harness.key(core::tui::KeyCode::Right) == core::tui::EventResult::Handled);
    }
    rows = harness.draw();
    CHECK(page->pan() == 3);
    // The left side of the frame has panned out of view.
    CHECK(rows.at(12).find("foot") == 2);
    CHECK(harness.key(core::tui::KeyCode::End) == core::tui::EventResult::Handled);
    CHECK(page->pan() == 11);
    CHECK(harness.key(core::tui::KeyCode::Home) == core::tui::EventResult::Handled);
    CHECK(page->pan() == 0);
}

// Mutation: leave the mark out (the clipped row shows no ellipsis).
TEST_CASE("tui page: a region whose content does not fit is marked in its last row", "[tui][regions][page]") {
    using morph::tui::detail::PageImpl;
    using morph::tui::detail::PageRegionImpl;
    Harness harness{45, 18};
    ui::PageGeometry const sheet{.width = ui::Mm{100}, .height = ui::Mm{60}, .margins = ui::PageMargins{ui::Mm{10}}};
    auto const page = harness.make<PageImpl>(nullptr, sheet);
    // 5 mm is one row; two lines of content do not fit it.
    auto const box = harness.make<PageRegionImpl>(page.get(), ui::RegionGeometry{.anchor = ui::PageAnchor::Offset,
                                                                                 .x = ui::Mm{20},
                                                                                 .y = ui::Mm{15},
                                                                                 .width = ui::Mm{40},
                                                                                 .height = ui::Mm{5}});
    auto const first = harness.make<TextImpl>(box.get());
    auto const second = harness.make<TextImpl>(box.get());
    first->setText("one");
    second->setText("two");
    Rows const rows = harness.draw();
    CHECK(box->overflow());
    CHECK(rows.at(5).find("…") != std::string::npos);
    CHECK(rows.at(5).find("one") != std::string::npos);
}

// Mutation: give the handles no keys (a user without a pointer cannot size the panes).
TEST_CASE("tui splitter: a focused handle moves with the arrow keys and reports each move", "[tui][regions]") {
    Harness harness{21, 3};
    auto const splitter = harness.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const left = harness.make<TextImpl>(splitter.get());
    auto const right = harness.make<TextImpl>(splitter.get());
    std::vector<std::vector<int>> reports;
    left->setText("L");
    right->setText("R");
    splitter->setOnResize([&](std::vector<int> sizes) { reports.push_back(std::move(sizes)); });
    static_cast<void>(harness.draw());
    harness.focus(*splitter);
    CHECK(harness.key(core::tui::KeyCode::Right) == core::tui::EventResult::Handled);
    REQUIRE(reports.size() == 1);
    CHECK(reports.back() == std::vector<int>{11, 9});
    static_cast<void>(harness.draw());
    CHECK(harness.key(core::tui::KeyCode::Home) == core::tui::EventResult::Handled);
    CHECK(reports.back() == std::vector<int>{1, 19});
    CHECK(harness.key(core::tui::KeyCode::Up) == core::tui::EventResult::Ignored);
}

// Mutation: give a pane that never had a size one cell in moveHandle.
TEST_CASE("tui splitter: a pane hidden from the start shows its content once a handle was moved", "[tui][regions]") {
    Harness harness{30, 3};
    auto const splitter = harness.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const left = harness.make<TextImpl>(splitter.get());
    auto const middle = harness.make<TextImpl>(splitter.get());
    auto const right = harness.make<TextImpl>(splitter.get());
    left->setText("L");
    middle->setText("details");
    middle->setVisible(false);
    right->setText("R");
    static_cast<void>(harness.draw());
    harness.focus(*splitter);
    CHECK(harness.key(core::tui::KeyCode::Right) == core::tui::EventResult::Handled);
    middle->setVisible(true);
    static_cast<void>(harness.draw());
    REQUIRE(splitter->extents().size() == 3);
    CHECK(splitter->extents().at(1) == 7);
}

// Mutation: take the press anywhere on a pane as one on the handle beside it.
TEST_CASE("tui splitter: a press on a pane's text takes no handle", "[tui][regions]") {
    Harness harness{21, 3};
    auto const splitter = harness.make<SplitterImpl>(nullptr, ui::Axis::Horizontal);
    auto const left = harness.make<TextImpl>(splitter.get());
    auto const right = harness.make<TextImpl>(splitter.get());
    int reports = 0;
    left->setText("aaaaaaaaaa");
    right->setText("R");
    splitter->setOnResize([&](std::vector<int> const&) { ++reports; });
    static_cast<void>(harness.draw());
    harness.sgr(report(0, {.x = 9, .y = 0}, 'M'));
    harness.sgr(report(32, {.x = 4, .y = 0}, 'M'));
    harness.sgr(report(0, {.x = 4, .y = 0}, 'm'));
    CHECK(reports == 0);
    CHECK(splitter->extents() == std::vector<int>{10, 10});
}

// Mutation: give the title one row whatever the header asks for (the caption then hides the field).
TEST_CASE("tui collapsible: a header field with a caption shows its caption and its text", "[tui][regions]") {
    Harness harness{30, 4};
    auto const section = harness.make<CollapsibleImpl>(nullptr);
    section->setTitle("Notes");
    auto const field = harness.make<TextInputImpl>(section.get(), ui::TextInputMode::SingleLine);
    section->setHeader(*field);
    field->setCaption("Name", true);
    field->setText("Ada");
    Rows const rows = harness.draw();
    REQUIRE(rows.size() >= 2);
    CHECK(rows.at(0).contains("Name"));
    CHECK(rows.at(1).contains("Ada"));
}

// Mutation: read every quote as the start of a quoted path.
TEST_CASE("tui drop zone: an apostrophe inside an unquoted path is the path's own", "[tui][regions]") {
    CHECK(parsePastedPaths("/home/o'neill/a.csv") == Paths{"/home/o'neill/a.csv"});
    CHECK(parsePastedPaths("/it's.csv '/b c.csv'") == Paths{"/it's.csv", "/b c.csv"});
    // A shell's way to write one inside quotes still reads.
    CHECK(parsePastedPaths("'/home/o'\\''neill/a.csv'") == Paths{"/home/o'neill/a.csv"});
}

// Mutation: act wherever the press falls on the widget.
TEST_CASE("tui fields: a press beside a button or a checkbox does nothing", "[tui][regions]") {
    Harness harness{30, 4};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const button = harness.make<ButtonImpl>(column.get());
    auto const box = harness.make<CheckboxImpl>(column.get());
    int clicks = 0;
    int toggles = 0;
    button->setLabel("Go");
    button->setOnClick([&] { ++clicks; });
    box->setLabel("Agree");
    box->setDescription("To the terms");
    box->setOnToggle([&](bool) { ++toggles; });
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click({.x = 20, .y = 0}));
    CHECK(clicks == 0);
    static_cast<void>(harness.click({.x = 2, .y = 0}));
    CHECK(clicks == 1);
    static_cast<void>(harness.click({.x = 20, .y = 1}));
    static_cast<void>(harness.click({.x = 2, .y = 2}));
    CHECK(toggles == 0);
    static_cast<void>(harness.click({.x = 5, .y = 1}));
    CHECK(toggles == 1);
}

// Mutation: draw the marks over the last cells of the text.
TEST_CASE("tui fields: marks stand beside a value, never over it", "[tui][regions]") {
    Harness harness{12, 1};
    auto const field = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    field->setAlign(ui::Align::End);
    field->setText("12345");
    field->setErrors({"refused"});
    CHECK(harness.draw() == Rows{"      12345!"});
}

// Mutation: run the field's own Ctrl+W whatever is declared around it.
TEST_CASE("tui chords: a container's Ctrl+W wins over a text field's word deletion", "[tui][chords]") {
    Harness harness{30, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    field->setText("one two");
    auto const press = core::tui::KeyEvent{
        .key = core::tui::keyCodeFromCodepoint(U'w'), .modifiers = core::tui::Modifier::Ctrl, .codepoint = U'w'};
    static_cast<void>(harness.draw());
    harness.focus(*field);
    static_cast<void>(harness.key(core::tui::KeyCode::End));
    std::vector<std::string> chords;
    column->setKeys({"Ctrl+W"}, [&](std::string chord) { chords.push_back(std::move(chord)); });
    static_cast<void>(harness.send(press));
    CHECK(chords == std::vector<std::string>{"Ctrl+W"});
    CHECK(harness.draw() == Rows{"one two"});
    column->setKeys({}, {});
    static_cast<void>(harness.send(press));
    CHECK(harness.draw() == Rows{"one"});
}

// Mutation: hand Up and Down to the one-line editor, which does nothing with them.
TEST_CASE("tui chords: a one-line field leaves Up and Down to the containers around it", "[tui][chords]") {
    Harness harness{30, 3};
    auto const field = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    auto const area = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Multiline);
    area->setText("a\nb");
    static_cast<void>(harness.draw());
    harness.focus(*field);
    CHECK(harness.key(core::tui::KeyCode::Up) == core::tui::EventResult::Ignored);
    CHECK(harness.key(core::tui::KeyCode::Down, core::tui::Modifier::Shift) == core::tui::EventResult::Ignored);
    harness.focus(*area);
    CHECK(harness.key(core::tui::KeyCode::Down) == core::tui::EventResult::Handled);
}

// Mutation: let a dialog take no chord (`Ctrl+Enter` on it never runs).
TEST_CASE("tui chords: a chord declared on a dialog runs", "[tui][chords]") {
    Harness harness{40, 10};
    auto const dialog = harness.make<DialogImpl>(nullptr);
    auto const field = harness.make<TextInputImpl>(dialog.get(), ui::TextInputMode::SingleLine);
    std::vector<std::string> chords;
    dialog->setKeys({"F5"}, [&](std::string chord) { chords.push_back(std::move(chord)); });
    dialog->setOpen(true);
    static_cast<void>(harness.draw());
    harness.focus(*field);
    CHECK(harness.key(core::tui::KeyCode::F5) == core::tui::EventResult::Handled);
    CHECK(chords == std::vector<std::string>{"F5"});
}

// Mutation: hide the widget without finishing its field's edit.
TEST_CASE("tui fields: what is typed is committed before its container is hidden", "[tui][regions]") {
    Harness harness{30, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    std::vector<std::string> commits;
    field->setOnCommit([&](std::string text) { commits.push_back(std::move(text)); });
    static_cast<void>(harness.draw());
    harness.focus(*field);
    static_cast<void>(harness.type("ab"));
    CHECK(commits.empty());
    column->setVisible(false);
    CHECK(commits == std::vector<std::string>{"ab"});
}
