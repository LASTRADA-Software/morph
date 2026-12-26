// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/reactive/detail/graph.hpp>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "test_support.hpp"
#include "ui_test_support.hpp"

namespace ui = morph::ui;

namespace {

using morph::reactive::Runtime;
using morph::reactive::Signal;
using morph::testing::intKey;
using ui::testing::RecordingBackend;
using Owner = morph::testing::StepExecutor;
using Probe = morph::testing::OwnerProbeRecorder;
using Lines = std::vector<std::string>;

struct Item {
    std::int64_t id = 0;
    std::string name;
    int qty = 0;
    bool operator==(Item const&) const = default;
};

struct Fixture {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<std::vector<Item>> items{runtime,
                                    {{.id = 1, .name = "apple", .qty = 3}, {.id = 2, .name = "pear", .qty = 5}}};
    Signal<std::vector<ui::Key>> selection{runtime, {}};
    std::vector<ui::Key> activated;

    ui::Node view() {
        return ui::table<Item>(
            {{.label = "Name"}, {.label = "Qty", .width = ui::Sizing::fixed(6)}}, [this] { return items.get(); },
            [](Item const& item) { return ui::Key{item.id}; },
            [](Signal<Item> const& item) {
                return std::vector<ui::Node>{ui::text({.text = [&item] { return item.get().name; }}),
                                             ui::text({.text = [&item] { return std::to_string(item.get().qty); }})};
            },
            {.selectionMode = ui::SelectionMode::Single,
             .selection = [this] { return selection.get(); },
             .onSelectionChange = [this](std::vector<ui::Key> keys,
                                         ui::SelectionChange /*change*/) { selection.set(std::move(keys)); },
             .onActivate = [this](ui::Key key) { activated.push_back(std::move(key)); }});
    }
};

ui::Key keyOf(Item const& item) { return ui::Key{item.id}; }

// One cell per column: the name.
std::vector<ui::Node> nameCell(Signal<Item> const& item) {
    return {ui::text({.text = [&item] { return item.get().name; }})};
}

std::vector<Item> fruit() {
    return {{.id = 1, .name = "apple", .qty = 3}, {.id = 2, .name = "pear", .qty = 5}, {.id = 3, .name = "plum"}};
}

void removeItem(Signal<std::vector<Item>>& items, std::int64_t itemId) {
    items.mutate([itemId](std::vector<Item>& rows) {
        std::erase_if(rows, [itemId](Item const& item) { return item.id == itemId; });
    });
}

}  // namespace

TEST_CASE("ui::table: columns, keyed rows of cells, selection after the rows", "[ui]") {
    Fixture fixture;
    ui::Mounted const mounted{fixture.runtime, fixture.backend, fixture.view()};
    CHECK(fixture.backend.dump() ==
          "Table#1 columns=[Name:content,Qty:fixed(6)] selection=[] selectionMode=Single showHeader=true\n"
          "  Row#2 gap=0 rowKey=1\n"
          "    Text#3 role=Normal text=apple\n"
          "    Text#4 role=Normal text=3\n"
          "  Row#5 gap=0 rowKey=2\n"
          "    Text#6 role=Normal text=pear\n"
          "    Text#7 role=Normal text=5\n");
    CHECK(fixture.backend.log().back() == "set Table#1 selection=[]");
}

TEST_CASE("ui::table: a user's selection comes back through the selection prop", "[ui]") {
    Fixture fixture;
    ui::Mounted const mounted{fixture.runtime, fixture.backend, fixture.view()};
    fixture.backend.clearLog();
    fixture.backend.selectRows(1, {intKey(2)});
    fixture.owner.runAll();
    CHECK(fixture.selection.peek() == std::vector<ui::Key>{intKey(2)});
    // The table shows the user's selection already, so the binding sends nothing back.
    CHECK(fixture.backend.prop(1, "selection") == "[2]");
    CHECK(fixture.backend.log().empty());
}

TEST_CASE("ui::table: activating a row reports its key", "[ui]") {
    Fixture fixture;
    ui::Mounted const mounted{fixture.runtime, fixture.backend, fixture.view()};
    fixture.backend.activateRow(1, intKey(1));
    CHECK(fixture.activated == std::vector<ui::Key>{intKey(1)});
}

TEST_CASE("ui::table: a new row is told its key once; a reorder only moves", "[ui]") {
    Fixture fixture;
    ui::Mounted const mounted{fixture.runtime, fixture.backend, fixture.view()};

    fixture.backend.clearLog();
    fixture.items.mutate([](std::vector<Item>& rows) { rows.push_back({.id = 3, .name = "plum", .qty = 1}); });
    fixture.owner.runAll();
    CHECK(fixture.backend.log() == Lines{"create Row#8 in Table#1", "set Row#8 gap=0", "create Text#9 in Row#8",
                                         "set Text#9 text=plum", "set Text#9 role=Normal", "create Text#10 in Row#8",
                                         "set Text#10 text=1", "set Text#10 role=Normal", "set Row#8 rowKey=3"});

    fixture.backend.clearLog();
    fixture.items.set({{.id = 2, .name = "pear", .qty = 5},
                       {.id = 1, .name = "apple", .qty = 3},
                       {.id = 3, .name = "plum", .qty = 1}});
    fixture.owner.runAll();
    CHECK(fixture.backend.log() == Lines{"move Row#2 to 1"});
}

TEST_CASE("ui::table: an empty rows, key or cells function is refused where it is written", "[ui]") {
    std::vector<ui::TableColumn> const columns{{.label = "Name"}};
    auto const rows = [] { return fruit(); };
    CHECK_THROWS_AS(ui::table<Item>(columns, {}, keyOf, nameCell), std::invalid_argument);
    CHECK_THROWS_AS(ui::table<Item>(columns, rows, {}, nameCell), std::invalid_argument);
    CHECK_THROWS_AS(ui::table<Item>(columns, rows, keyOf, std::function<std::vector<ui::Node>(Signal<Item> const&)>{}),
                    std::invalid_argument);
    CHECK_THROWS_AS(ui::table<Item>(columns, rows, keyOf, std::function<ui::TableRowView(Signal<Item> const&)>{}),
                    std::invalid_argument);
}

TEST_CASE("ui::table: a row given a tone outside a table is refused when it mounts", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    ui::Row toned{.children = {ui::text({.text = "x"})}};
    toned.tone = ui::Prop<std::optional<ui::Tone>>{std::optional<ui::Tone>{ui::Tone::Ok}};
    CHECK_THROWS_AS((ui::Mounted{runtime, backend, ui::row(std::move(toned))}), std::logic_error);
}

TEST_CASE("ui::table: column captions are escaped as list items", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    ui::Mounted const mounted{runtime, backend,
                              ui::table<Item>(
                                  {{.label = "a,b"}, {.label = "x=[y]:z", .width = ui::Sizing::stretch(2)}},
                                  [] { return std::vector<Item>{}; }, keyOf,
                                  [](Signal<Item> const& item) {
                                      return std::vector<ui::Node>{
                                          ui::text({.text = [&item] { return item.get().name; }}),
                                          ui::text({.text = [&item] { return std::to_string(item.get().qty); }})};
                                  })};
    CHECK(backend.prop(1, "columns") == "[a\\,b:content,x\\=\\[y\\]:z:stretch(2)]");
}

TEST_CASE("ui::table: a row whose cells are not one per column is refused and reported; the others mount", "[ui]") {
    Owner owner;
    Probe const probe{owner.coreExecutor()};
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<std::vector<Item>> items{runtime, {{.id = 1, .name = "apple"}, {.id = 2, .name = "pear"}}};
    // Two columns. Pear gets one cell; plum gets a null second cell.
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>(
            {{.label = "Name"}, {.label = "Qty"}}, [&items] { return items.get(); }, keyOf,
            [](Signal<Item> const& item) {
                std::vector<ui::Node> cells{ui::text({.text = [&item] { return item.get().name; }})};
                if (item.peek().id == 1) {
                    cells.push_back(ui::text({.text = "-"}));
                } else if (item.peek().id == 3) {
                    cells.push_back(nullptr);
                }
                return cells;
            })};
    CHECK(probe.count(morph::reactive::detail::site::kEffectThrew) == 1);
    CHECK(backend.dump() ==
          "Table#1 columns=[Name:content,Qty:content] selection=[] selectionMode=None showHeader=true\n"
          "  Row#2 gap=0 rowKey=1\n"
          "    Text#3 role=Normal text=apple\n"
          "    Text#4 role=Normal text=-\n");

    items.set({{.id = 1, .name = "apple"}, {.id = 3, .name = "plum"}});
    owner.runAll();
    CHECK(probe.count(morph::reactive::detail::site::kEffectThrew) == 2);
    CHECK(backend.all("Row") == std::vector<int>{2});
}

TEST_CASE("ui::table: a selected key without a row marks nothing until its row arrives, and stays selected", "[ui]") {
    Fixture fixture;
    ui::Mounted const mounted{fixture.runtime, fixture.backend, fixture.view()};
    fixture.backend.clearLog();
    fixture.selection.set({intKey(3)});
    fixture.owner.runAll();
    CHECK(fixture.backend.log() == Lines{"set Table#1 selection=[]"});

    fixture.backend.clearLog();
    fixture.items.mutate([](std::vector<Item>& rows) { rows.push_back({.id = 3, .name = "plum", .qty = 1}); });
    fixture.owner.runAll();
    CHECK(fixture.backend.prop(1, "selection") == "[3]");
    CHECK(fixture.backend.log().back() == "set Row#8 rowKey=3");  // marked by the widget, not by a setter

    // A reorder keeps the mark.
    fixture.items.set({{.id = 3, .name = "plum", .qty = 1},
                       {.id = 1, .name = "apple", .qty = 3},
                       {.id = 2, .name = "pear", .qty = 5}});
    fixture.owner.runAll();
    CHECK(fixture.backend.prop(1, "selection") == "[3]");

    // Its row going unmarks it; the key stays requested, so its row coming back marks it again.
    removeItem(fixture.items, 3);
    fixture.owner.runAll();
    CHECK(fixture.backend.prop(1, "selection") == "[]");
    fixture.items.mutate([](std::vector<Item>& rows) { rows.push_back({.id = 3, .name = "plum", .qty = 1}); });
    fixture.owner.runAll();
    CHECK(fixture.backend.prop(1, "selection") == "[3]");

    // None of that was the user's doing: the handler never ran, so the application's selection is untouched.
    CHECK(fixture.selection.peek() == std::vector<ui::Key>{intKey(3)});
}

TEST_CASE("ui::table: a Multiple table reports every selected key, in the user's order", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    std::vector<std::vector<ui::Key>> reported;
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>({{.label = "Name"}}, [] { return fruit(); }, keyOf, nameCell,
                        {.selectionMode = ui::SelectionMode::Multiple,
                         .onSelectionChange = [&reported](std::vector<ui::Key> keys, ui::SelectionChange /*change*/) {
                             reported.push_back(std::move(keys));
                         }})};
    backend.selectRows(1, {intKey(3), intKey(1)});
    CHECK(reported == std::vector<std::vector<ui::Key>>{{intKey(3), intKey(1)}});
    CHECK(backend.prop(1, "selection") == "[3,1]");
}

TEST_CASE("ui::table: a user's change reports the selected rows only, and drops keys still waiting for a row",
          "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<std::vector<Item>> items{runtime, {{.id = 1, .name = "apple"}, {.id = 3, .name = "plum"}}};
    std::vector<std::vector<ui::Key>> reported;
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>({{.label = "Name"}}, [&items] { return items.get(); }, keyOf, nameCell,
                        {.selectionMode = ui::SelectionMode::Multiple,
                         .selection = std::vector<ui::Key>{intKey(1), intKey(2)},
                         .onSelectionChange = [&reported](std::vector<ui::Key> keys, ui::SelectionChange /*change*/) {
                             reported.push_back(std::move(keys));
                         }})};
    CHECK(backend.prop(1, "selection") == "[1]");  // 2 waits for its row

    backend.selectRows(1, {intKey(3), intKey(1)});
    CHECK(reported == std::vector<std::vector<ui::Key>>{{intKey(3), intKey(1)}});
    CHECK(backend.prop(1, "selection") == "[3,1]");

    // The user's change replaced the requested keys: row 2 arriving now is not selected.
    items.mutate([](std::vector<Item>& rows) { rows.push_back({.id = 2, .name = "pear"}); });
    owner.runAll();
    CHECK(backend.prop(1, "selection") == "[3,1]");
    CHECK(reported.size() == 1);
}

TEST_CASE("ui::table: selectRows and activateRow refuse what a user cannot do", "[ui]") {
    Fixture fixture;
    ui::Mounted const mounted{fixture.runtime, fixture.backend, fixture.view()};
    CHECK_THROWS_AS(fixture.backend.selectRows(1, {intKey(9)}), std::logic_error);             // no such row
    CHECK_THROWS_AS(fixture.backend.selectRows(1, {intKey(1), intKey(2)}), std::logic_error);  // Single
    CHECK_THROWS_AS(fixture.backend.selectRows(1, {intKey(1), intKey(1)}), std::logic_error);  // one row twice
    CHECK_THROWS_AS(fixture.backend.activateRow(1, intKey(9)), std::logic_error);
    CHECK_THROWS_AS(fixture.backend.selectRows(3, {intKey(1)}), std::logic_error);  // a Text
    CHECK_THROWS_AS(fixture.backend.activateRow(2, intKey(1)), std::logic_error);   // a Row
    CHECK(fixture.activated.empty());
    CHECK(fixture.selection.peek().empty());

    // A table without selection still activates.
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    std::vector<ui::Key> activated;
    ui::Mounted const plain{
        runtime, backend,
        ui::table<Item>({{.label = "Name"}}, [] { return fruit(); }, keyOf, nameCell,
                        {.onActivate = [&activated](ui::Key key) { activated.push_back(std::move(key)); }})};
    CHECK_THROWS_AS(backend.selectRows(1, {intKey(1)}), std::logic_error);
    backend.activateRow(1, intKey(2));
    CHECK(activated == std::vector<ui::Key>{intKey(2)});
}

TEST_CASE("ui::table: a hidden or disabled table takes no selection and no activation", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<bool> shown{runtime, false};
    Signal<bool> enabled{runtime, true};
    int calls = 0;
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>(
            {{.label = "Name"}}, [] { return fruit(); }, keyOf, nameCell,
            {.selectionMode = ui::SelectionMode::Single,
             .onSelectionChange = [&calls](std::vector<ui::Key> const&, ui::SelectionChange /*change*/) { ++calls; },
             .onActivate = [&calls](ui::Key const&) { ++calls; },
             .common = {.visible = [&shown] { return shown.get(); },
                        .enabled = [&enabled] { return enabled.get(); }}})};
    backend.selectRows(1, {intKey(1)});
    backend.activateRow(1, intKey(1));
    CHECK(calls == 0);
    CHECK(backend.prop(1, "selection") == "[]");

    shown.set(true);
    enabled.set(false);
    owner.runAll();
    backend.selectRows(1, {intKey(1)});
    backend.activateRow(1, intKey(1));
    CHECK(calls == 0);

    enabled.set(true);
    owner.runAll();
    backend.selectRows(1, {intKey(1)});
    backend.activateRow(1, intKey(1));
    CHECK(calls == 2);
}

TEST_CASE("ui::table: a callback that throws is reported and goes no further", "[ui]") {
    Owner owner;
    Probe const probe{owner.coreExecutor()};
    Runtime runtime{owner};
    RecordingBackend backend;
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>(
            {{.label = "Name"}}, [] { return fruit(); }, keyOf, nameCell,
            {.selectionMode = ui::SelectionMode::Single,
             .onSelectionChange = [](std::vector<ui::Key> const&,
                                     ui::SelectionChange /*change*/) { throw std::runtime_error{"selection failed"}; },
             .onActivate = [](ui::Key const&) { throw std::runtime_error{"activation failed"}; }})};
    CHECK_NOTHROW(backend.selectRows(1, {intKey(2)}));
    CHECK_NOTHROW(backend.activateRow(1, intKey(2)));
    CHECK(probe.count(ui::detail::site::kCallbackThrew) == 2);
}

TEST_CASE("ui::table: activating a row may remove it, and a selection may empty the table", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<std::vector<Item>> items{runtime, fruit()};
    // Larger than std::function's inline buffer, so each handler's closure lives on the heap, where ASan watches it.
    std::string const note(64, 'n');
    bool rowAliveAfterWrite = false;
    std::string seenAfter;
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>(
            {{.label = "Name"}}, [&items] { return items.get(); }, keyOf, nameCell,
            {.selectionMode = ui::SelectionMode::Single,
             .onSelectionChange =
                 [&items, &seenAfter, note = note](std::vector<ui::Key> const&, ui::SelectionChange /*change*/) {
                     items.set({});
                     seenAfter = note + "cleared";
                 },
             .onActivate =
                 [&items, &backend, &rowAliveAfterWrite, &seenAfter, note = note](ui::Key const& key) {
                     removeItem(items, std::get<std::int64_t>(key));
                     rowAliveAfterWrite = backend.exists(4);
                     seenAfter = note + "removed";
                 }})};
    std::size_t const mountedNodes = runtime.core()->liveNodes();

    backend.clearLog();
    backend.activateRow(1, intKey(2));  // Row#4, with Text#5
    CHECK(rowAliveAfterWrite);
    CHECK(seenAfter == note + "removed");
    owner.runAll();
    CHECK(backend.log() == Lines{"destroy Text#5", "destroy Row#4"});
    // The row's signal, and its text's Computed and Effect, are gone with it.
    CHECK(runtime.core()->liveNodes() == mountedNodes - 3);

    backend.selectRows(1, {intKey(3)});
    CHECK(seenAfter == note + "cleared");
    owner.runAll();
    CHECK(backend.dump() == "Table#1 columns=[Name:content] selection=[] selectionMode=Single showHeader=true\n");
}

TEST_CASE("ui::table: a callback may destroy the whole view, its table included", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    std::size_t const before = runtime.core()->liveNodes();
    std::string const note(64, 'n');
    std::unique_ptr<ui::Mounted> view;
    std::string seenAfter;
    auto const build = [&] {
        view = std::make_unique<ui::Mounted>(
            runtime, backend,
            ui::table<Item>({{.label = "Name"}}, [] { return fruit(); }, keyOf, nameCell,
                            {.selectionMode = ui::SelectionMode::Single,
                             .onSelectionChange =
                                 [&view, &seenAfter, note = note](std::vector<ui::Key> const& keys,
                                                                  ui::SelectionChange /*change*/) {
                                     view.reset();
                                     seenAfter = note + std::to_string(keys.size());
                                 },
                             .onActivate =
                                 [&view, &seenAfter, note = note](ui::Key const& key) {
                                     view.reset();
                                     seenAfter = note + std::to_string(std::get<std::int64_t>(key));
                                 }}));
    };

    build();
    int const table = backend.idOf(view->root());
    backend.activateRow(table, intKey(2));
    CHECK(view == nullptr);
    CHECK_FALSE(backend.exists(table));
    CHECK(seenAfter == note + "2");
    CHECK(runtime.core()->liveNodes() == before);

    build();
    int const second = backend.idOf(view->root());
    backend.selectRows(second, {intKey(1)});
    CHECK(view == nullptr);
    CHECK_FALSE(backend.exists(second));
    CHECK(seenAfter == note + "1");
    CHECK(runtime.core()->liveNodes() == before);
}

TEST_CASE("ui::table: above its threshold, only the window's rows get a widget, and a scroll moves it", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    std::vector<Item> const ten = [] {
        std::vector<Item> rows;
        for (std::int64_t i = 0; i < 10; ++i) {
            rows.push_back(Item{.id = i, .name = "row-" + std::to_string(i)});
        }
        return rows;
    }();
    Signal<std::vector<Item>> items{runtime, ten};
    ui::Mounted const mounted{runtime, backend,
                              ui::table<Item>({{.label = "Name"}}, [&items] { return items.get(); }, keyOf, nameCell,
                                              {.virtualize = {.threshold = 5, .overscan = 2}})};
    int const table = backend.idOf(mounted.root());

    // Before any scroll is reported, the bootstrap window realizes the first `overscan` rows -- here, 2.
    CHECK(backend.exists(table));
    CHECK(backend.dump().contains("text=row-0"));
    CHECK(backend.dump().contains("text=row-1"));
    CHECK_FALSE(backend.dump().contains("text=row-5"));
    CHECK(backend.prop(table, "realizedWindow") == "0+2/10");

    // A reported scroll realizes the rows now wanted and releases the ones no longer in range (± overscan).
    backend.scrollTable(table, 5, 2);
    owner.runAll();
    std::string const scrolled = backend.dump();
    CHECK_FALSE(scrolled.contains("text=row-0\n"));
    CHECK(scrolled.contains("text=row-3"));  // 5 - overscan(2)
    CHECK(scrolled.contains("text=row-5"));
    CHECK(scrolled.contains("text=row-6"));
    CHECK(scrolled.contains("text=row-8"));  // 5 + 2 + overscan(2) - 1
    CHECK_FALSE(scrolled.contains("text=row-9\n"));

    // A dewindowed row's state keeps tracking data changes: row 0 is not realized, but changing its name and
    // scrolling back to it shows the new name, not a stale one from before it was dewindowed.
    items.mutate([](std::vector<Item>& rows) { rows.at(0).name = "renamed"; });
    owner.runAll();
    // A pure data change does not disturb the window already in effect.
    CHECK(backend.prop(table, "realizedWindow") == "3+6/10");
    backend.scrollTable(table, 0, 2);
    owner.runAll();
    // Window {0,2} ± overscan(2): rows 0-3 realized (0 has no lower margin to clamp against).
    CHECK(backend.prop(table, "realizedWindow") == "0+4/10");
    CHECK(backend.dump().contains("renamed"));
    CHECK_FALSE(backend.dump().contains("text=row-0\n"));
}

namespace {

std::vector<Item> itemsNamed(std::int64_t count) {
    std::vector<Item> rows;
    rows.reserve(static_cast<std::size_t>(count));
    for (std::int64_t i = 0; i < count; ++i) {
        rows.push_back(Item{.id = i, .name = "row-" + std::to_string(i)});
    }
    return rows;
}

}  // namespace

// Mutation: leave the window unapplied after a reconcile, or never report the realized extent from the rows Effect.
TEST_CASE("ui::table: rows that arrive after the mount are windowed and reported", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<std::vector<Item>> items{runtime, itemsNamed(3)};
    ui::Mounted const mounted{runtime, backend,
                              ui::table<Item>({{.label = "Name"}}, [&items] { return items.get(); }, keyOf, nameCell,
                                              {.virtualize = {.threshold = 5, .overscan = 2}})};
    int const table = backend.idOf(mounted.root());
    CHECK(backend.prop(table, "realizedWindow").empty());
    CHECK(backend.dump().contains("text=row-2"));

    items.set(itemsNamed(10));
    owner.runAll();
    CHECK(backend.prop(table, "realizedWindow") == "0+2/10");
    CHECK_FALSE(backend.dump().contains("text=row-5"));
}

// Mutation: `reconcileWindowed` letting the failure out before the window is applied (the table keeps its old window,
// and select-all covers the rows it had).
TEST_CASE("ui::table: a row that fails to build leaves the others windowed and selectable", "[ui]") {
    Owner owner;
    Probe const probe{owner.coreExecutor()};
    Runtime runtime{owner};
    RecordingBackend backend;
    constexpr std::int64_t kFailing = 9;
    Signal<std::vector<Item>> items{runtime, itemsNamed(6)};
    std::vector<ui::Key> selected;
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>(
            {{.label = "Name"}}, [&items] { return items.get(); }, keyOf,
            [](Signal<Item> const& item) -> std::vector<ui::Node> {
                if (item.peek().id == kFailing) {
                    throw std::runtime_error{"no cells for this row"};
                }
                return nameCell(item);
            },
            {.virtualize = {.threshold = 5, .overscan = 2},
             .selectionMode = ui::SelectionMode::Multiple,
             .onSelectionChange = [&selected](std::vector<ui::Key> keys, ui::SelectionChange /*change*/) {
                 selected = std::move(keys);
             }})};
    int const table = backend.idOf(mounted.root());
    REQUIRE(backend.prop(table, "realizedWindow") == "0+2/6");

    items.set(itemsNamed(10));  // the last row fails
    owner.runAll();
    CHECK(probe.count(morph::reactive::detail::site::kEffectThrew) == 1);
    CHECK(backend.prop(table, "realizedWindow") == "0+2/9");
    backend.scrollTable(table, 5, 2);
    owner.runAll();
    CHECK(backend.dump().contains("text=row-6"));
    REQUIRE(backend.press(table, "Ctrl+A"));
    owner.runAll();
    CHECK(selected.size() == 9);
    CHECK_FALSE(std::ranges::contains(selected, intKey(kFailing)));
}

// Mutation: leave the dewindowed rows blank, or the old window reported, once the count drops below the threshold.
TEST_CASE("ui::table: dropping below the threshold realizes every row and reports them all", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<std::vector<Item>> items{runtime, itemsNamed(10)};
    ui::Mounted const mounted{runtime, backend,
                              ui::table<Item>({{.label = "Name"}}, [&items] { return items.get(); }, keyOf, nameCell,
                                              {.virtualize = {.threshold = 5, .overscan = 2}})};
    int const table = backend.idOf(mounted.root());
    REQUIRE(backend.prop(table, "realizedWindow") == "0+2/10");

    items.set(itemsNamed(4));
    owner.runAll();
    CHECK(backend.prop(table, "realizedWindow") == "0+4/4");
    for (int i = 0; i < 4; ++i) {
        CHECK(backend.dump().contains("text=row-" + std::to_string(i)));
    }
}

// Mutation: build a toggle's selection from the realized rows alone instead of from every key the data holds.
// Mutation: keep the candidate of a row realized by a scroll (it outlives the row's widget, and the next content
// mounted focuses it: freed memory under AddressSanitizer, the wrong input without).
TEST_CASE("ui::table: an autofocus input of a row scrolled into view takes no focus, then or later", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<std::int64_t> which{runtime, 0};
    auto const focusing = [](Signal<Item> const& /*item*/) {
        return std::vector<ui::Node>{ui::textInput({.common = {.autofocus = true}})};
    };
    ui::Mounted const mounted{
        runtime, backend,
        ui::column(
            {.children = {ui::table<Item>({{.label = "Name"}}, [] { return itemsNamed(50); }, keyOf, focusing,
                                          {.virtualize = {.threshold = 5, .overscan = 2}}),
                          ui::switchOf({.selector = [&which] { return ui::Key{which.get()}; },
                                        .cases = {{.key = intKey(0), .node = ui::text({.text = "first"})},
                                                  {.key = intKey(1), .node = ui::text({.text = "later"})}}})}})};
    int const table = backend.all("Table").front();
    REQUIRE(backend.focused() != 0);
    // The first row's input goes with its row, and the focus with it; none of the rows scrolled in takes it.
    backend.scrollTable(table, 30, 3);
    owner.runAll();
    CHECK(backend.focused() == 0);
    backend.scrollTable(table, 0, 3);
    owner.runAll();
    which.set(1);
    owner.runAll();
    REQUIRE(backend.dump().contains("text=later"));
    CHECK(backend.focused() == 0);
}

TEST_CASE("ui::table: a Ctrl-click in a windowed table keeps selected keys whose rows are not realized", "[ui]") {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    std::vector<std::vector<ui::Key>> reported;
    std::vector<ui::Key> every;
    every.reserve(10);
    for (std::int64_t id = 0; id < 10; ++id) {
        every.push_back(intKey(id));
    }
    ui::Mounted const mounted{
        runtime, backend,
        ui::table<Item>({{.label = "Name"}}, [] { return itemsNamed(10); }, keyOf, nameCell,
                        {.virtualize = {.threshold = 5, .overscan = 2},
                         .selectionMode = ui::SelectionMode::Multiple,
                         .selection = every,
                         .onSelectionChange = [&reported](std::vector<ui::Key> keys, ui::SelectionChange /*change*/) {
                             reported.push_back(std::move(keys));
                         }})};
    int const table = backend.idOf(mounted.root());
    REQUIRE(backend.prop(table, "realizedWindow") == "0+2/10");

    backend.clickRow(table, intKey(0), ui::RowClick::Toggle);
    REQUIRE(reported.size() == 1);
    CHECK(reported.back().size() == 9);
    backend.clickRow(table, intKey(0), ui::RowClick::Toggle);
    REQUIRE(reported.size() == 2);
    CHECK(reported.back().size() == 10);
}

// Mutation: leave `onGroupFilter` unwired in `bindTableConfig` (the group's button reports nothing), or record
// `columnGroups` without escaping its label (the label's `:` reads as the separator).
TEST_CASE("ui::table: filter buttons, groups, resizes, copy and menus reach their handlers through the mount",
          "[ui]") {
    Fixture fixture;
    Signal<std::vector<std::size_t>> filtered{fixture.runtime, {1}};
    std::vector<std::string> reported;
    auto const note = [&reported](std::string text) { reported.push_back(std::move(text)); };
    ui::TableOptions options;
    options.menu = [](std::optional<std::size_t> column) {
        return std::vector<ui::MenuEntry>{{.label = column ? "Hide column" : "Columns"}};
    };
    options.onMenu = [note](std::optional<std::size_t> column, std::vector<std::size_t> path) {
        note("menu " + (column ? std::to_string(*column) : std::string{"-"}) + "/" + std::to_string(path.front()));
    };
    options.onColumnResize = [note](std::size_t column, std::optional<int> units) {
        note("resize " + std::to_string(column) + "=" + (units ? std::to_string(*units) : std::string{"none"}));
    };
    options.onFilter = [note](std::size_t column) { note("filter " + std::to_string(column)); };
    options.filtered = [&filtered] { return filtered.get(); };
    options.columnGroups =
        std::vector<ui::TableColumnGroup>{{.label = "Lot: A+B", .first = 0, .count = 2, .filtered = true}};
    options.onGroupFilter = [note](std::size_t group) { note("group " + std::to_string(group)); };
    options.onCopy = [note] { note("copy"); };
    ui::Mounted const mounted{fixture.runtime, fixture.backend,
                              ui::table<Item>(
                                  {{.label = "Name", .filterable = true}, {.label = "Qty", .filterable = true}},
                                  [&fixture] { return fixture.items.get(); }, keyOf,
                                  [](Signal<Item> const& item) {
                                      return std::vector<ui::Node>{
                                          ui::text({.text = [&item] { return item.get().name; }}),
                                          ui::text({.text = [&item] { return std::to_string(item.get().qty); }})};
                                  },
                                  std::move(options))};
    int const table = fixture.backend.find("Table", "showHeader", "true").value_or(0);
    CHECK(fixture.backend.prop(table, "columns") == "[Name:content;filterable=true,Qty:content;filterable=true]");
    CHECK(fixture.backend.prop(table, "filtered") == "[1]");
    CHECK(fixture.backend.prop(table, "columnGroups") == R"([Lot\: A\+B:0+2;filtered=true])");
    CHECK(fixture.backend.headerName(table, 1) == "Qty, filtered");
    CHECK(fixture.backend.headerName(table, 0) == "Name");
    filtered.set({0});
    fixture.owner.runAll();
    CHECK(fixture.backend.prop(table, "filtered") == "[0]");
    fixture.backend.clickFilter(table, 0);
    fixture.backend.clickGroupFilter(table, 0);
    fixture.backend.resizeColumn(table, 1, 9);
    fixture.backend.resizeColumn(table, 1, std::nullopt);
    fixture.backend.pressCopy(table);
    fixture.backend.chooseMenu(table, 1, {"Hide column"});
    fixture.backend.chooseMenu(table, std::nullopt, {"Columns"});
    fixture.owner.runAll();
    CHECK(reported == std::vector<std::string>{"filter 0", "group 0", "resize 1=9", "resize 1=none", "copy",
                                               "menu 1/0", "menu -/0"});
    CHECK_THROWS_AS(fixture.backend.clickGroupFilter(table, 1), std::logic_error);
    CHECK_THROWS_AS(fixture.backend.chooseMenu(table, 0, {"Sort"}), std::logic_error);
}
