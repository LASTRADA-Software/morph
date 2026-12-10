// SPDX-License-Identifier: Apache-2.0
//
// Mount-layer measurements for the table row virtualization design (docs/superpowers/specs,
// "Table row virtualization — design", Task 0): hidden, so ctest never runs it; run it by tag on
// a Release build:
//
//   morph_bench_mount "[.benchmark]"
//
// Each scenario writes its wall times and the live reactive nodes and the cell widgets (text and checkbox) the mount
// holds as benchmark records (tests/bench/bench_harness.hpp) when MORPH_BENCH_OUT is set.
//
// Two questions, both load-bearing for that design's Option A (a row's reactive state stays alive
// for every key in the data; only its widget comes and goes with the viewport):
//
// 1. Whether the cost of mounting a table is roughly linear in its rows: an O(rows x columns)
//    column-width rescan in the mount path once made a table past ~2,000 rows exhaust memory and
//    never finish mounting. If the cost is linear, the remaining problem is purely the
//    realized-widget count at very large row counts, not a second compounding defect.
// 2. Whether a row's cost scales mostly with its cell count (the realized widget tree the eager
//    mount builds for every row today) or is already dominated by fixed per-row overhead regardless
//    of content, which is the closest approximation this codebase can make today to "scope-only
//    mounting cost" -- there is no widget-less mount path to measure directly before Task 1 builds
//    one, so this compares a minimal-cell row against a multi-cell row at the same row counts as a
//    proxy, not a direct measurement of Option A's premise.
//
// Uses RecordingBackend (no real Qt Quick widgets), so these numbers isolate the view-tree mount's
// own cost from any toolkit rendering cost -- a lower bound on what a real backend will cost, not
// an upper one.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/testing/step_executor.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/view.hpp>
#include <numeric>
#include <print>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"

namespace ui = morph::ui;

namespace {

using Clock = std::chrono::steady_clock;
using morph::reactive::Runtime;
using morph::reactive::Signal;
using Owner = morph::testing::StepExecutor;
using ui::testing::RecordingBackend;

struct Spread {
    double median = 0;
    double p10 = 0;
    double p90 = 0;
    std::vector<double> samples;
};

Spread spreadOf(std::vector<double> samples) {
    auto const stats = morph::bench::summarize(samples);
    return Spread{.median = stats.median, .p10 = stats.p10, .p90 = stats.p90, .samples = std::move(samples)};
}

int runsFor(std::size_t rows) {
    if (rows >= 5000) {
        return 3;
    }
    return rows >= 1000 ? 5 : 9;
}

void printHeader(char const* title) {
    std::println("\n{}\n\n| scenario | rows | median ms | p10-p90 ms | live nodes |\n|---|---:|---:|---:|---:|",
                 title);
}

void printRow(std::string const& scenario, std::size_t rows, Spread const& spread, std::size_t liveNodes,
              std::size_t widgets) {
    std::println("| {} | {} | {:.2f} | {:.2f}-{:.2f} | {} |", scenario, rows, spread.median, spread.p10, spread.p90,
                 liveNodes);
    static_cast<void>(std::fflush(stdout));
    morph::bench::Case bench{"mount", scenario};
    bench.param("rows", rows);
    bench.time("wall", spread.samples);
    bench.count("live nodes", static_cast<double>(liveNodes));
    bench.count("widgets", static_cast<double>(widgets));
}

struct Row {
    std::int64_t id = 0;
    std::string name;
    std::string description;
    bool picked = false;
};

std::vector<Row> rowsOf(std::size_t count) {
    std::vector<Row> rows;
    rows.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        rows.push_back(Row{.id = static_cast<std::int64_t>(i),
                           .name = "row-" + std::to_string(i),
                           .description = "a description long enough to be realistic for row " + std::to_string(i),
                           .picked = i % 2 == 0});
    }
    return rows;
}

// The shape that exposed the column-width rescan: one checkbox cell plus two text cells per row -- the realized
// widget tree an eager mount builds today for every row, regardless of whether it is visible.
ui::Node multiCellTable(std::vector<Row> const& data) {
    return ui::table<Row>(
        {{.label = "Picked"}, {.label = "Name"}, {.label = "Description"}}, [data] { return data; },
        [](Row const& row) { return ui::Key{row.id}; },
        [](Signal<Row> const& row) {
            return std::vector<ui::Node>{ui::checkbox({.checked = [&row] { return row.get().picked; }}),
                                         ui::text({.text = [&row] { return row.get().name; }}),
                                         ui::text({.text = [&row] { return row.get().description; }})};
        });
}

// The minimal row shape: one text cell, nothing else -- the closest proxy available today to "just
// the row's state, no meaningful widget tree," since there is no widget-less mount path to measure
// directly.
ui::Node minimalCellTable(std::vector<Row> const& data) {
    return ui::table<Row>(
        {{.label = "Name"}}, [data] { return data; }, [](Row const& row) { return ui::Key{row.id}; },
        [](Signal<Row> const& row) {
            return std::vector<ui::Node>{ui::text({.text = [&row] { return row.get().name; }})};
        });
}

void measureMount(std::string const& scenario, std::size_t rows,
                  std::function<ui::Node(std::vector<Row> const&)> const& build) {
    std::vector<Row> const data = rowsOf(rows);
    std::vector<double> samples;
    std::size_t liveNodes = 0;
    std::size_t widgets = 0;
    for (int run = 0; run < runsFor(rows); ++run) {
        Owner owner;
        Runtime runtime{owner};
        RecordingBackend backend;
        auto const began = Clock::now();
        {
            ui::Mounted const mounted{runtime, backend, build(data)};
            samples.push_back(std::chrono::duration<double, std::milli>(Clock::now() - began).count());
            liveNodes = runtime.core()->liveNodes();
            widgets = backend.all("Text").size() + backend.all("Checkbox").size();
        }
    }
    printRow(scenario, rows, spreadOf(samples), liveNodes, widgets);
}

constexpr std::array<std::size_t, 6> kSizes{500, 1000, 2000, 5000, 10000, 20000};

}  // namespace

TEST_CASE("mount benchmark: a multi-cell table", "[.benchmark][mount]") {
    printHeader("Mounting a multi-cell table (one checkbox cell and two text cells per row)");
    for (std::size_t const rows : kSizes) {
        measureMount("multi-cell (checkbox + 2 text)", rows, multiCellTable);
    }
}

TEST_CASE("mount benchmark: a minimal single-cell row, as a proxy for state-only mounting cost",
          "[.benchmark][mount]") {
    printHeader(
        "Mounting a minimal table (one text cell per row) -- the closest available proxy for "
        "scope-only cost without a widget-less mount path");
    for (std::size_t const rows : kSizes) {
        measureMount("minimal (1 text cell)", rows, minimalCellTable);
    }
}

namespace {

// How many entries of the backend's operation log begin with @p verb (`set`, `move`, `create`, `destroy`).
std::size_t operationsOf(RecordingBackend const& backend, std::string_view verb) {
    return static_cast<std::size_t>(std::ranges::count_if(backend.log(), [verb](std::string const& entry) {
        return entry.starts_with(verb) && entry[verb.size()] == ' ';
    }));
}

double millisSince(Clock::time_point began) {
    return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
}

// The millisecond samples divided by `divisor` and scaled by `unitsPerMilli`.
std::vector<double> perUnit(std::vector<double> const& millis, double divisor, double unitsPerMilli) {
    std::vector<double> out;
    out.reserve(millis.size());
    for (double const sample : millis) {
        out.push_back(sample * unitsPerMilli / divisor);
    }
    return out;
}

}  // namespace

// A column of 1,000 text widgets whose text reads one signal: the mount, then one write that every text follows. The
// recording backend logs each property write, which is what a toolkit backend turns into a property lookup and a set.
TEST_CASE("mount benchmark: 1000 text widgets", "[.benchmark][mount]") {
    constexpr std::size_t kTexts = 1000;
    std::println(
        "\nMounting a column of {} texts, then one signal write every text follows\n\n"
        "| step | median ms | p10-p90 ms | property writes | operations |\n|---|---:|---:|---:|---:|",
        kTexts);
    std::vector<double> mounts;
    std::vector<double> updates;
    std::size_t mountWrites = 0;
    std::size_t mountOperations = 0;
    std::size_t updateWrites = 0;
    std::size_t updateOperations = 0;
    std::size_t widgets = 0;
    for (int run = 0; run < 15; ++run) {
        Owner owner;
        Runtime runtime{owner};
        Signal<int> tick{runtime, 0};
        RecordingBackend backend;
        std::vector<ui::Node> children;
        children.reserve(kTexts);
        for (std::size_t i = 0; i < kTexts; ++i) {
            children.push_back(ui::text(
                {.text = [&tick, i] { return "item " + std::to_string(i) + " tick " + std::to_string(tick.get()); }}));
        }
        auto const began = Clock::now();
        ui::Mounted const mounted{runtime, backend, ui::column({.children = std::move(children)})};
        mounts.push_back(millisSince(began));
        widgets = backend.all("Text").size();
        mountWrites = operationsOf(backend, "set");
        mountOperations = backend.log().size();

        backend.clearLog();
        auto const updateBegan = Clock::now();
        tick.set(1);
        owner.runAll(1'000'000);
        updates.push_back(millisSince(updateBegan));
        updateWrites = operationsOf(backend, "set");
        updateOperations = backend.log().size();
    }
    REQUIRE(widgets == kTexts);
    REQUIRE(updateWrites == kTexts);
    for (auto const& [step, samples] : {std::pair{"mount", &mounts}, std::pair{"one signal write", &updates}}) {
        auto const stats = morph::bench::summarize(*samples);
        bool const mount = std::string_view{step} == "mount";
        std::println("| {} | {:.2f} | {:.2f}-{:.2f} | {} | {} |", step, stats.median, stats.p10, stats.p90,
                     mount ? mountWrites : updateWrites, mount ? mountOperations : updateOperations);
        morph::bench::Case bench{"mount", std::string{"1,000 text widgets: "} + step};
        bench.param("widgets", kTexts);
        bench.time("wall", *samples);
        bench.count("property writes", static_cast<double>(mount ? mountWrites : updateWrites));
        bench.count("backend operations", static_cast<double>(mount ? mountOperations : updateOperations));
        if (mount) {
            bench.count("widgets", static_cast<double>(widgets));
        }
    }
}

namespace {

enum class Reorder : std::uint8_t { Reverse, RotateByOne, Shuffle };

constexpr std::array<std::string_view, 3> kReorderNames{"reverse", "move the last row to the front",
                                                        "shuffle (fixed seed)"};

std::vector<Row> reordered(std::vector<Row> rows, Reorder how) {
    switch (how) {
        case Reorder::Reverse:
            std::ranges::reverse(rows);
            break;
        case Reorder::RotateByOne:
            std::ranges::rotate(rows, rows.end() - 1);
            break;
        case Reorder::Shuffle: {
            // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp) -- a fixed seed keeps the case reproducible
            std::mt19937 rng{7};
            std::ranges::shuffle(rows, rng);
            break;
        }
        default:
            break;
    }
    return rows;
}

}  // namespace

// A keyed list whose rows come back in another order: no row is created or destroyed, every widget is kept, and the
// children are brought into the new order by moves. The recording backend logs each move, so a count of them is the
// size of the reorder, and the time per move is flat while a move costs the same at every size.
TEST_CASE("mount benchmark: reordering a keyed list", "[.benchmark][mount]") {
    std::println(
        "\nA keyed list of text rows brought into another order\n\n"
        "| reorder | rows | median ms | p10-p90 ms | moves | us per move | ns per row |\n"
        "|---|---:|---:|---:|---:|---:|---:|");
    for (auto const how : {Reorder::Reverse, Reorder::RotateByOne, Reorder::Shuffle}) {
        for (std::size_t const rows : {1000UZ, 5000UZ, 20000UZ}) {
            std::vector<Row> const data = rowsOf(rows);
            std::vector<double> samples;
            std::size_t moves = 0;
            std::size_t creates = 0;
            std::size_t destroys = 0;
            std::size_t widgets = 0;
            for (int run = 0; run < runsFor(rows); ++run) {
                Owner owner;
                Runtime runtime{owner};
                Signal<std::vector<Row>> list{runtime, data};
                RecordingBackend backend;
                ui::Mounted const mounted{
                    runtime, backend,
                    ui::forEach<Row>(
                        list, [](Row const& row) { return ui::Key{row.id}; },
                        [](Signal<Row> const& row) { return ui::text({.text = [&row] { return row.get().name; }}); })};
                REQUIRE(backend.all("Text").size() == rows);
                backend.clearLog();
                auto next = reordered(data, how);
                auto const began = Clock::now();
                list.set(std::move(next));
                owner.runAll(1'000'000);
                samples.push_back(millisSince(began));
                moves = operationsOf(backend, "move");
                creates = operationsOf(backend, "create");
                destroys = operationsOf(backend, "destroy");
                widgets = backend.all("Text").size();
            }
            REQUIRE(widgets == rows);
            REQUIRE(creates == 0);
            REQUIRE(destroys == 0);
            REQUIRE(moves > 0);
            auto const stats = morph::bench::summarize(samples);
            auto const perMove = std::vector{stats.median * 1e3 / static_cast<double>(moves)};
            std::println("| {} | {} | {:.2f} | {:.2f}-{:.2f} | {} | {:.2f} | {:.0f} |",
                         kReorderNames.at(static_cast<std::size_t>(how)), rows, stats.median, stats.p10, stats.p90,
                         moves, perMove.front(), stats.median * 1e6 / static_cast<double>(rows));
            static_cast<void>(std::fflush(stdout));
            morph::bench::Case bench{"mount", std::string{"reorder a keyed list: "} +
                                                  std::string{kReorderNames.at(static_cast<std::size_t>(how))}};
            bench.param("rows", rows);
            bench.time("wall", samples);
            bench.time("wall per move", perUnit(samples, static_cast<double>(moves), 1e3), "us");
            bench.time("wall per row", perUnit(samples, static_cast<double>(rows), 1e6), "ns");
            bench.count("child moves", static_cast<double>(moves));
            bench.count("widgets created", static_cast<double>(creates));
            bench.count("widgets destroyed", static_cast<double>(destroys));
        }
    }
}

namespace {

// A runtime, its backend and the mounted tree, at stable addresses: the tree reads the runtime and the backend.
struct MountRig {
    Owner owner;
    Runtime runtime{owner};
    RecordingBackend backend;
    Signal<int> tick{runtime, 0};
    Signal<std::vector<Row>> list{runtime, {}};
    std::unique_ptr<ui::Mounted> mounted;
};

}  // namespace

// Retired instructions of the mount layer: a table of 2,000 three-cell rows mounted, a column of 1,000 texts mounted
// and then following one signal write, and a keyed list of 5,000 rows shuffled. The rigs are built before the counted
// region, which holds the mount or the write and the owner's drain.
TEST_CASE("mount benchmark: instructions per row mounted, per text mounted and per row moved",
          "[.benchmark][mount][instructions]") {
    constexpr std::size_t kTableRows = 2000;
    constexpr std::size_t kTexts = 1000;
    constexpr std::size_t kListRows = 5000;
    morph::bench::Case bench{"mount", "instructions of the mount layer"};
    {
        std::vector<Row> const data = rowsOf(kTableRows);
        morph::bench::recordInstructions(
            bench, "instructions per row mounted, multi-cell table", static_cast<double>(kTableRows),
            morph::bench::kDefaultInstructionTolerance, [] { return std::make_unique<MountRig>(); },
            [&](std::unique_ptr<MountRig>& rig) {
                rig->mounted = std::make_unique<ui::Mounted>(rig->runtime, rig->backend, multiCellTable(data));
            });
    }
    auto const texts = [&](MountRig& rig) {
        std::vector<ui::Node> children;
        children.reserve(kTexts);
        for (std::size_t i = 0; i < kTexts; ++i) {
            auto const read = [&rig, i] {
                return "item " + std::to_string(i) + " tick " + std::to_string(rig.tick.get());
            };
            children.push_back(ui::text({.text = read}));
        }
        return ui::column({.children = std::move(children)});
    };
    morph::bench::recordInstructions(
        bench, "instructions per text mounted", static_cast<double>(kTexts),
        morph::bench::kDefaultInstructionTolerance, [] { return std::make_unique<MountRig>(); },
        [&](std::unique_ptr<MountRig>& rig) {
            rig->mounted = std::make_unique<ui::Mounted>(rig->runtime, rig->backend, texts(*rig));
        });
    morph::bench::recordInstructions(
        bench, "instructions per text following one signal write", static_cast<double>(kTexts),
        morph::bench::kDefaultInstructionTolerance,
        [&] {
            auto rig = std::make_unique<MountRig>();
            rig->mounted = std::make_unique<ui::Mounted>(rig->runtime, rig->backend, texts(*rig));
            return rig;
        },
        [](std::unique_ptr<MountRig>& rig) {
            rig->tick.set(1);
            rig->owner.runAll(1'000'000);
        });
    std::vector<Row> const data = rowsOf(kListRows);
    morph::bench::recordInstructions(
        bench, "instructions per row of a shuffled keyed list", static_cast<double>(kListRows),
        morph::bench::kDefaultInstructionTolerance,
        [&] {
            auto rig = std::make_unique<MountRig>();
            rig->list.set(data);
            rig->mounted = std::make_unique<ui::Mounted>(
                rig->runtime, rig->backend,
                ui::forEach<Row>(
                    rig->list, [](Row const& row) { return ui::Key{row.id}; },
                    [](Signal<Row> const& row) { return ui::text({.text = [&row] { return row.get().name; }}); }));
            return rig;
        },
        [&](std::unique_ptr<MountRig>& rig) {
            rig->list.set(reordered(data, Reorder::Shuffle));
            rig->owner.runAll(1'000'000);
        });
}
