// SPDX-License-Identifier: Apache-2.0
//
// Terminal frontend frame measurements: what one frame costs, and how many widgets it measures, for a widget tree of
// growing size. A frame is what `Session::draw` runs through the backend: fit the roots to the screen, then draw
// the screen. Hidden, so ctest never runs it; run it by tag on a Release build:
//
//   morph_bench_tui_frame "[.benchmark]"
//
// The tree is a column of panels, each with a header and nine body widgets. Every header and body widget is a
// probe that counts the times it is asked for its natural size and the times it is painted, so a frame's measuring
// is counted from outside the widgets under test. A count is per frame and exact: a second run of one build
// reproduces it. Wall time is per frame, from several samples.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/tui/Canvas.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <morph/ui/backend.hpp>
#include <print>
#include <string>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "tui/container_widgets.hpp"
#include "tui/leaf_widgets.hpp"
#include "tui/widget.hpp"
#include "tui_harness.hpp"

namespace ui = morph::ui;
using morph::tui::detail::BusyImpl;
using morph::tui::detail::Context;
using morph::tui::detail::PanelImpl;
using morph::tui::detail::StackImpl;
using morph::tui::testing::Harness;
using morph::tui::testing::ResizableOutput;

namespace {

/// A widget that counts how often it is measured and painted. It is as wide as a short label and one row high.
class Probe final : public morph::tui::detail::TuiWidget<ui::SpacerWidget> {
public:
    explicit Probe(Context& context) : TuiWidget{context} { adopt(morph::tui::detail::makeView(*this)); }

protected:
    [[nodiscard]] core::tui::Size measureNatural() const override {
        ++_measures;
        return {.width = 12, .height = 1};
    }

public:
    void paint(core::tui::Canvas& canvas) override {
        ++_paints;
        canvas.putString(0, 0, "probe", canvas.theme().textNormal);
    }
    /// A change the widget asks to be drawn for.
    void touch() const { refresh(); }
    [[nodiscard]] std::uint64_t measures() const noexcept { return _measures; }
    [[nodiscard]] std::uint64_t paints() const noexcept { return _paints; }
    void resetCounts() const noexcept {
        _measures = 0;
        _paints = 0;
    }

private:
    mutable std::uint64_t _measures = 0;
    mutable std::uint64_t _paints = 0;
};

constexpr int kBodyPerPanel = 9;

/// A column of `panels` panels, each with a probe header and `kBodyPerPanel` probes in its body.
struct Tree {
    Tree(Harness& harness, std::size_t panels) {
        root = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
        for (std::size_t i = 0; i < panels; ++i) {
            auto panel = harness.make<PanelImpl>(root.get());
            panel->setTitle("section");
            auto header = harness.make<Probe>(panel.get());
            panel->setHeader(*header);
            probes.push_back(header.get());
            owned.push_back(std::move(header));
            for (int body = 0; body < kBodyPerPanel; ++body) {
                auto leaf = harness.make<Probe>(panel.get());
                probes.push_back(leaf.get());
                owned.push_back(std::move(leaf));
            }
            panelsOwned.push_back(std::move(panel));
        }
    }
    ~Tree() {
        // Children first, as a mount tears down: each owner outlives what it holds.
        owned.clear();
        panelsOwned.clear();
    }
    Tree(Tree const&) = delete;
    Tree& operator=(Tree const&) = delete;
    Tree(Tree&&) = delete;
    Tree& operator=(Tree&&) = delete;

    /// Every widget in the tree: the root, the panels and the probes.
    [[nodiscard]] std::size_t widgets() const noexcept { return 1 + panelsOwned.size() + probes.size(); }

    struct Tally {
        std::uint64_t measureCalls = 0;
        std::uint64_t widgetsMeasured = 0;
        std::uint64_t paintCalls = 0;
    };
    /// What the probes counted since the last `reset`.
    [[nodiscard]] Tally tally() const {
        Tally out;
        for (Probe const* const probe : probes) {
            out.measureCalls += probe->measures();
            out.widgetsMeasured += probe->measures() > 0 ? 1U : 0U;
            out.paintCalls += probe->paints();
        }
        return out;
    }
    void reset() const {
        for (Probe const* const probe : probes) {
            probe->resetCounts();
        }
    }

    std::unique_ptr<StackImpl> root;
    std::vector<std::unique_ptr<PanelImpl>> panelsOwned;
    std::vector<std::unique_ptr<Probe>> owned;
    std::vector<Probe*> probes;
};

struct Size {
    std::size_t panels;
};

constexpr std::array<Size, 3> kSizes{{{5}, {45}, {450}}};

// How many frames one timed block draws, so a small tree is timed over more than the clock's own tick.
std::size_t framesFor(std::size_t panels) { return std::max<std::size_t>(4, 4000 / panels / 4); }

enum class Scenario : std::uint8_t { Idle, Spinner, OneWidget };

constexpr std::array<char const*, 3> kScenarioNames{"idle frame", "idle frame with a spinner", "one widget changed"};

char const* nameOf(Scenario scenario) { return kScenarioNames.at(static_cast<std::size_t>(scenario)); }

}  // namespace

TEST_CASE("tui benchmark: a frame over a widget tree", "[.benchmark][tui]") {
    std::println(
        "\nOne frame (fit, then draw) over a column of panels, probes counting the measures\n\n"
        "| scenario | widgets | frame us (median) | p10-p90 us | measure calls | widgets measured | paint calls |\n"
        "|---|---:|---:|---:|---:|---:|---:|");
    for (auto const scenario : {Scenario::Idle, Scenario::Spinner, Scenario::OneWidget}) {
        for (auto const size : kSizes) {
            auto output = std::make_unique<ResizableOutput>(core::tui::Size{.width = 120, .height = 40});
            auto const* const terminal = output.get();
            Harness harness{std::move(output)};
            Tree tree{harness, size.panels};
            std::unique_ptr<BusyImpl> busy;
            if (scenario == Scenario::Spinner) {
                busy = harness.make<BusyImpl>(nullptr);
                busy->setLabel("working");
                busy->setActive(true);
            }
            auto const frame = [&] {
                if (scenario == Scenario::Spinner) {
                    ++harness.context().animationFrame;  // what the frontend's animation timer does
                    harness.context().screen->invalidate();
                } else if (scenario == Scenario::OneWidget) {
                    tree.probes.front()->touch();
                }
                static_cast<void>(harness.drawOnly());
            };
            frame();  // the first frame, which places everything

            // One frame, counted.
            tree.reset();
            int const framesBefore = terminal->frames();
            frame();
            auto const tally = tree.tally();
            int const drawn = terminal->frames() - framesBefore;

            auto const frames = framesFor(size.panels);
            auto const samples = morph::bench::repeat({.warmup = 2, .runs = 15}, [&] {
                for (std::size_t i = 0; i < frames; ++i) {
                    frame();
                }
            });
            std::vector<double> perFrameUs;
            perFrameUs.reserve(samples.size());
            for (double const ms : samples) {
                perFrameUs.push_back(ms * 1e3 / static_cast<double>(frames));
            }
            auto const stats = morph::bench::summarize(perFrameUs);
            std::println("| {} | {} | {:.1f} | {:.1f}-{:.1f} | {} | {} | {} |", nameOf(scenario), tree.widgets(),
                         stats.median, stats.p10, stats.p90, tally.measureCalls, tally.widgetsMeasured,
                         tally.paintCalls);
            static_cast<void>(std::fflush(stdout));

            morph::bench::Case bench{"tui", std::string{"frame over a widget tree: "} + nameOf(scenario)};
            bench.param("widgets", tree.widgets());
            bench.time("wall per frame", perFrameUs, "us");
            bench.count("measure calls per frame", static_cast<double>(tally.measureCalls));
            bench.count("widgets measured per frame", static_cast<double>(tally.widgetsMeasured));
            bench.count("paint calls per frame", static_cast<double>(tally.paintCalls));
            bench.count("frames sent to the terminal", static_cast<double>(drawn));
        }
    }
}
