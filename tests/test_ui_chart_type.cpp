// SPDX-License-Identifier: Apache-2.0

// Application series types: the name and its registration, the loader's refusal of a name not registered, what a
// composer's shapes reach the backend as, the chart's rules held over them, and the fallback when they are broken.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/ui/author.hpp>
#include <morph/ui/chart_type.hpp>
#include <morph/ui/document.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
namespace author = morph::ui::author;
namespace math = morph::math;
using ui::testing::Harness;

namespace {

math::Rational whole(std::int64_t value) { return math::Rational{value, math::DecimalPlaces{0}}; }

// A shape of @p kind over @p points, named @p label.
ui::ChartShape shape(ui::ChartShapeKind kind, std::string label, std::span<ui::ChartTypePoint const> points) {
    return ui::ChartShape{.kind = kind, .label = std::move(label), .points = {points.begin(), points.end()}};
}

// Registers the types these tests draw with, once for the process; false when one did not register.
bool registered() {
    static bool const once = [] {
        using Points = std::span<ui::ChartTypePoint const>;
        std::vector<bool> results;
        // A bar to each point with a point on its tip.
        results.push_back(ui::registerChartType("test.lollipop", [](Points points) {
            return ui::ChartComposition{.shapes = {shape(ui::ChartShapeKind::Bars, "stem", points),
                                                   shape(ui::ChartShapeKind::Points, "head", points)},
                                        .bands = {}};
        }));
        // The points joined, a peak marked at position 1, and a band under them.
        results.push_back(ui::registerChartType("test.peak", [](Points points) {
            ui::ChartShape line = shape(ui::ChartShapeKind::Line, "", points);
            line.points.push_back(ui::ChartTypePoint{
                .at = whole(1), .y = whole(100), .xLabel = "", .tone = ui::Tone::Err, .note = "peak"});
            return ui::ChartComposition{
                .shapes = {std::move(line)},
                .bands = {ui::ChartShapeBand{.from = whole(0), .to = whole(50), .label = "ok", .tone = ui::Tone::Ok}}};
        }));
        // The points as one bar series.
        results.push_back(ui::registerChartType("test.bar", [](Points points) {
            return ui::ChartComposition{.shapes = {shape(ui::ChartShapeKind::Bars, "", points)}, .bands = {}};
        }));
        // A line of 3000 points, the greatest at 1500.
        results.push_back(ui::registerChartType("test.long", [](Points /*points*/) {
            ui::ChartShape line{.kind = ui::ChartShapeKind::Line, .label = "", .points = {}};
            for (std::int64_t at = 0; at < 3000; ++at) {
                line.points.push_back(ui::ChartTypePoint{.at = whole(at),
                                                         .y = whole(at == 1500 ? 1000 : at % 7),
                                                         .xLabel = "",
                                                         .tone = std::nullopt,
                                                         .note = ""});
            }
            return ui::ChartComposition{.shapes = {std::move(line)}, .bands = {}};
        }));
        results.push_back(ui::registerChartType("test.throws", [](Points /*points*/) -> ui::ChartComposition {
            throw std::runtime_error{"the application's code failed"};
        }));
        results.push_back(ui::registerChartType("test.many", [](Points points) {
            ui::ChartComposition many;
            for (int index = 0; index < 5; ++index) {
                many.shapes.push_back(shape(ui::ChartShapeKind::Line, std::format("s{}", index), points));
            }
            return many;
        }));
        results.push_back(ui::registerChartType("test.nameless", [](Points points) {
            return ui::ChartComposition{
                .shapes = {shape(ui::ChartShapeKind::Line, "", points), shape(ui::ChartShapeKind::Points, "", points)},
                .bands = {}};
        }));
        results.push_back(ui::registerChartType("test.twins", [](Points points) {
            return ui::ChartComposition{.shapes = {shape(ui::ChartShapeKind::Line, "same", points),
                                                   shape(ui::ChartShapeKind::Points, "same", points)},
                                        .bands = {}};
        }));
        results.push_back(ui::registerChartType("test.bands", [](Points points) {
            ui::ChartComposition banded{.shapes = {shape(ui::ChartShapeKind::Line, "", points)}, .bands = {}};
            for (std::int64_t index = 0; index < 9; ++index) {
                banded.bands.push_back(
                    ui::ChartShapeBand{.from = whole(index), .to = whole(index + 1), .label = "", .tone = {}});
            }
            return banded;
        }));
        results.push_back(ui::registerChartType("test.flat", [](Points points) {
            return ui::ChartComposition{
                .shapes = {shape(ui::ChartShapeKind::Line, "", points)},
                .bands = {ui::ChartShapeBand{.from = whole(5), .to = whole(5), .label = "", .tone = {}}}};
        }));
        results.push_back(ui::registerChartType("test.zero", [](Points /*points*/) {
            ui::ChartTypePoint const zero{
                .at = whole(0), .y = whole(0), .xLabel = "", .tone = std::nullopt, .note = ""};
            return ui::ChartComposition{.shapes = {shape(ui::ChartShapeKind::Line, "", std::span{&zero, 1})},
                                        .bands = {}};
        }));
        results.push_back(ui::registerChartType("test.wide", [](Points /*points*/) {
            ui::ChartShape bars{.kind = ui::ChartShapeKind::Bars, .label = "", .points = {}};
            for (std::int64_t at = 0; at < 1001; ++at) {
                bars.points.push_back(ui::ChartTypePoint{
                    .at = whole(at), .y = whole(1), .xLabel = "", .tone = std::nullopt, .note = ""});
            }
            return ui::ChartComposition{.shapes = {std::move(bars)}, .bands = {}};
        }));
        // A point at position 0, which a logarithmic horizontal axis cannot hold.
        results.push_back(ui::registerChartType("test.origin", [](Points points) {
            ui::ChartShape line = shape(ui::ChartShapeKind::Line, "", points);
            line.points.push_back(
                ui::ChartTypePoint{.at = whole(0), .y = whole(1), .xLabel = "", .tone = std::nullopt, .note = ""});
            return ui::ChartComposition{.shapes = {std::move(line)}, .bands = {}};
        }));
        // A band from 0, which a logarithmic value axis cannot hold.
        results.push_back(ui::registerChartType("test.floor", [](Points points) {
            return ui::ChartComposition{
                .shapes = {shape(ui::ChartShapeKind::Line, "", points)},
                .bands = {ui::ChartShapeBand{.from = whole(0), .to = whole(5), .label = "", .tone = {}}}};
        }));
        return std::ranges::all_of(results, [](bool one) { return one; });
    }();
    return once;
}

// A chart whose series are @p series, written out, with @p extra keys on the chart.
std::string chartOf(std::string_view series, std::string_view extra = "") {
    return std::format(R"({{ "vocab": "ui/1", "id": "types",
      "view": {{ "kind": "chart", "testId": "chart", "summary": "s" {}, "series": [ {} ] }} }})",
                       extra, series);
}

// A series of @p style over the points 2 and 3, with @p extra keys.
std::string twoPoints(std::string_view style, std::string_view extra = "") {
    return std::format(R"({{ "points": {{ "lit": [ {{"v": 2}}, {{"v": 3}} ] }}, "y": {{ "row": "v" }},
        "style": "{}" {} }})",
                       style, extra);
}

std::string prop(Harness const& h, std::string_view name) {
    return h.backend.prop(h.byTestId("Chart", "chart"), name);
}

// The reasons reported at @p path, joined by ` / `.
std::string reportedAt(Harness const& h, std::string_view path) {
    std::string reasons;
    for (ui::Refusal const& refusal : h.diagnostics) {
        if (refusal.path == path) {
            reasons += (reasons.empty() ? "" : " / ") + refusal.reason;
        }
    }
    return reasons;
}

// Why @p text is refused, as `path: reason`; `loads` when it is not.
std::string refusal(std::string const& text, ui::ChartTypes types = ui::ChartTypes::Registered) {
    auto const loaded = ui::loadDocumentText(text, ui::LoadOptions{.catalog = {}, .chartTypes = types});
    return loaded ? std::string{"loads"} : loaded.error().path + ": " + loaded.error().reason;
}

// The fallback's report for a series of @p style at `/view/series/<index>/style`.
std::string fallbackReport(std::string_view style, std::string_view why) {
    return std::format("the series type `{}` is not drawn: {}; its points are drawn unjoined", style, why);
}

}  // namespace

// Mutation: let a second dot through, or drop the length bound (`a.b.c` or the 65-byte name then has the form).
TEST_CASE("chart type: a name is <application>.<type>, each part a letter then letters, digits, _ or -",
          "[ui][chart][chart-type]") {
    for (std::string_view const good : {"lims.fit", "a.b", "Lab_1.step-line", "x.Y9"}) {
        INFO(good);
        CHECK(ui::chartTypeName(good));
    }
    std::string const longest = "a." + std::string(62, 'b');
    CHECK(ui::chartTypeName(longest));
    for (std::string_view const bad :
         {"", "lims", ".fit", "lims.", "lims.fit.x", "1a.b", "a.1b", "a b.c", "a._b", "line", "\xC3\xA4.b"}) {
        INFO(bad);
        CHECK_FALSE(ui::chartTypeName(bad));
    }
    CHECK_FALSE(ui::chartTypeName(longest + "c"));
}

// Mutation: let a later registration replace an earlier one (the second `reg.once` then registers).
TEST_CASE("chart type: a name registers once per process; a bad name or an empty composer registers nothing",
          "[ui][chart][chart-type]") {
    auto const composer = [](std::span<ui::ChartTypePoint const> /*points*/) { return ui::ChartComposition{}; };
    CHECK_FALSE(ui::chartTypeRegistered("reg.once"));
    CHECK(ui::registerChartType("reg.once", composer));
    CHECK(ui::chartTypeRegistered("reg.once"));
    // A second owner of the same name is told, and the first keeps it.
    CHECK_FALSE(ui::registerChartType("reg.once", composer));
    CHECK(static_cast<bool>(ui::chartTypeComposer("reg.once")));
    CHECK_FALSE(ui::registerChartType("reg", composer));
    CHECK_FALSE(ui::chartTypeRegistered("reg"));
    CHECK_FALSE(ui::registerChartType("reg.empty", ui::ChartComposer{}));
    CHECK_FALSE(ui::chartTypeRegistered("reg.empty"));
    CHECK_FALSE(static_cast<bool>(ui::chartTypeComposer("reg.never")));
}

// Mutation: skip the registry check at load (`test.unknown` then loads), or take any name with a dot (`a.b.c` then
// loads under `Any`).
TEST_CASE("chart type: the loader refuses a name not registered, unless told to take any well-formed one",
          "[ui][document][chart][chart-type]") {
    REQUIRE(registered());
    CHECK(refusal(chartOf(twoPoints("test.lollipop"))) == "loads");
    CHECK(refusal(chartOf(twoPoints("test.unknown"))) ==
          "/view/series/0/style: the series type `test.unknown` is not registered");
    CHECK(refusal(chartOf(twoPoints("test.unknown")), ui::ChartTypes::Any) == "loads");
    for (ui::ChartTypes const types : {ui::ChartTypes::Registered, ui::ChartTypes::Any}) {
        CHECK(refusal(chartOf(twoPoints("a.b.c")), types)
                  .starts_with("/view/series/0/style: an application series type is named `<application>.<type>`"));
    }
    // A name without a dot is a built-in style or refused as one.
    CHECK(refusal(chartOf(twoPoints("lollipop"))) ==
          "/view/series/0/style: a series `style` is `line`, `bars`, `scatter`, `histogram` or `box`");
    // It reads a line's keys.
    CHECK(refusal(chartOf(twoPoints("test.lollipop", R"(, "joined": true)"))) ==
          "/view/series/0/joined: a `test.lollipop` series is not joined");
    CHECK(refusal(chartOf(twoPoints("test.lollipop", R"(, "q1": {"row": "a"})"))) ==
          "/view/series/0/q1: `q1` is read by a `box` series alone");
}

// Mutation: skip the composition (the series then reaches the backend as unjoined points of its own), or ignore a
// composed shape's own label (both then take the series' empty one).
TEST_CASE("chart type: a composition reaches the backend as built-in shapes, never as the type",
          "[ui][interpreter][chart][chart-type]") {
    REQUIRE(registered());
    Harness h;
    auto const screen = h.mount(chartOf(twoPoints("test.lollipop")));
    CHECK(prop(h, "series") == "[stem;false;[@0,2;;|@1,3;;];bars,head;false;[@0,2;;|@1,3;;]]");
    CHECK(prop(h, "barSlot") == "1");
    CHECK(h.diagnostics.empty());
}

// Mutation: place a composed point at its index rather than its own position (the peak then sits at 0), drop the
// composed bands (`bands` then never shows), or leave composed values out of the axis (`yRange` then ends near 0).
TEST_CASE("chart type: composed points keep their positions and marks, and the axes hold them and their bands",
          "[ui][interpreter][chart][chart-type]") {
    REQUIRE(registered());
    Harness h;
    auto const screen = h.mount(chartOf(R"({ "label": "Load", "points": { "lit": [ {"v": 0} ] },
        "y": { "row": "v" }, "style": "test.peak" })"));
    CHECK(prop(h, "series") == "[Load;true;[@0,0;;|@1,100;err;peak]]");
    CHECK(prop(h, "yRange") == "[-5,105]");
    CHECK(prop(h, "xRange") == "[-0.05,1.05]");
    CHECK(prop(h, "bands") == "[ok@0..50;ok]");
}

// Mutation: stack before composing (B's bar then starts at the baseline).
TEST_CASE("chart type: a composed bars shape stacks with the chart's bars series",
          "[ui][interpreter][chart][chart-type]") {
    REQUIRE(registered());
    Harness h;
    auto const screen = h.mount(chartOf(R"(
        { "label": "A", "points": { "lit": [ {"v": 1} ] }, "y": { "row": "v" }, "style": "bars" },
        { "label": "C", "points": { "lit": [ {"v": 4} ] }, "y": { "row": "v" }, "style": "bars" },
        { "label": "B", "points": { "lit": [ {"v": 2} ] }, "y": { "row": "v" }, "style": "test.bar" })",
                                        R"(, "stacked": true)"));
    CHECK(prop(h, "series") == "[A;false;[@0,0..1;;];bars,C;false;[@0,1..5;;];bars,B;false;[@0,5..7;;];bars]");
}

// Mutation: skip the reduction of a long composed shape (it then draws all 3000).
TEST_CASE("chart type: a composed line longer than 1000 points is reduced, its peak kept",
          "[ui][interpreter][chart][chart-type]") {
    REQUIRE(registered());
    Harness h;
    auto const screen = h.mount(chartOf(twoPoints("test.long")));
    std::string const series = prop(h, "series");
    CHECK(std::ranges::count(series, '|') + 1 <= 1000);
    CHECK(series.contains("@1500,1000;;"));
    CHECK(h.diagnostics.empty());
}

// Mutation: drop any one check of a composition (that case then draws its shapes and reports nothing), or let a
// composer's exception through (the throwing case then fails the lowering).
TEST_CASE("chart type: a composition that breaks a chart rule, or throws, draws the series' points unjoined",
          "[ui][interpreter][chart][chart-type]") {
    REQUIRE(registered());
    struct Case {
        std::string_view style;
        std::string extra;
        std::string why;
    };
    std::vector<Case> const cases = {
        {.style = "test.throws", .extra = "", .why = "its composer threw"},
        {.style = "test.many", .extra = "", .why = "it composes 5 shapes, where the chart has room for 1 to 4"},
        {.style = "test.nameless", .extra = "", .why = "each of its two or more shapes has a label of its own"},
        {.style = "test.twins", .extra = "", .why = "each of its two or more shapes has a label of its own"},
        {.style = "test.bands", .extra = "", .why = "it composes 9 bands, where the chart has room for 8"},
        {.style = "test.flat", .extra = "", .why = "a band it composes does not have `from` below `to`"},
        {.style = "test.zero",
         .extra = R"(, "yScale": "log")",
         .why = "it composes a value a logarithmic axis cannot hold"},
        {.style = "test.lollipop",
         .extra = R"(, "yScale": "log")",
         .why = "a `bars` shape is drawn on linear axes and never beside a `histogram` or `box` series"},
        {.style = "test.wide", .extra = "", .why = "a `bars` shape draws at most 1000 points"},
    };
    for (Case const& one : cases) {
        INFO(one.style << one.extra);
        // What the same points draw as a document's unjoined line, on the same axes.
        Harness reference;
        auto const plain = reference.mount(chartOf(R"({ "points": { "lit": [ {"v": 2}, {"v": 3} ] },
            "y": { "row": "v" }, "joined": false })",
                                                   one.extra));
        Harness h;
        auto const screen = h.mount(chartOf(twoPoints(one.style), one.extra));
        CHECK(prop(h, "series") == prop(reference, "series"));
        CHECK(prop(h, "series").starts_with("[;false;[@0,"));
        CHECK(reportedAt(h, "/view/series/0/style") == fallbackReport(one.style, one.why));
    }
}

// Mutation: count only the series before a composition against the four (the lollipop's two shapes then draw, five
// series in all), or let a bars shape stand beside a box (it then draws).
TEST_CASE("chart type: a composition fits the room the chart's other series leave, and keeps bars off a box",
          "[ui][interpreter][chart][chart-type]") {
    REQUIRE(registered());
    {
        Harness h;
        auto const screen = h.mount(chartOf(twoPoints("test.lollipop", R"(, "label": "l")") + R"(,
            { "label": "a", "points": { "lit": [] }, "y": { "row": "v" } },
            { "label": "b", "points": { "lit": [] }, "y": { "row": "v" } },
            { "label": "c", "points": { "lit": [] }, "y": { "row": "v" } })"));
        CHECK(prop(h, "series") == "[l;false;[@0,2;;|@1,3;;],a;true;[],b;true;[],c;true;[]]");
        CHECK(reportedAt(h, "/view/series/0/style") ==
              fallbackReport("test.lollipop", "it composes 2 shapes, where the chart has room for 1 to 1"));
    }
    {
        Harness h;
        auto const screen = h.mount(chartOf(R"({ "label": "box", "points": { "lit": [] }, "y": { "row": "m" },
            "style": "box", "low": {"row": "lo"}, "q1": {"row": "a"}, "q3": {"row": "b"}, "high": {"row": "hi"} },)" +
                                            twoPoints("test.lollipop", R"(, "label": "l")")));
        CHECK(reportedAt(h, "/view/series/1/style") ==
              fallbackReport("test.lollipop",
                             "a `bars` shape is drawn on linear axes and never beside a `histogram` or `box` series"));
    }
}

// Mutation: draw an unregistered type as a joined line (the series then logs `true`), or report nothing.
TEST_CASE("chart type: a type not registered where the document is drawn falls back to unjoined points",
          "[ui][interpreter][chart][chart-type]") {
    Harness h;
    auto loaded = ui::loadDocumentText(chartOf(twoPoints("elsewhere.fit")),
                                       ui::LoadOptions{.catalog = h.catalog, .chartTypes = ui::ChartTypes::Any});
    REQUIRE(loaded);
    auto screen = h.interpreter.mount(std::make_shared<ui::Document const>(std::move(*loaded)), {}, h.backend, {});
    REQUIRE(screen);
    h.settle();
    CHECK(prop(h, "series") == "[;false;[@0,2;;|@1,3;;]]");
    CHECK(reportedAt(h, "/view/series/0/style") ==
          fallbackReport("elsewhere.fit", "it is not registered in this process"));
}

// Mutation: write `style` from `style` alone (the type is then lost and the series loads as a line).
TEST_CASE("chart type: the author builder writes a type as the series' style", "[ui][author][chart][chart-type]") {
    REQUIRE(registered());
    author::Node const node =
        author::chart({.summary = "s",
                       .series = {{.points = author::ref("runs"),
                                   .y = [](author::AnyHandle const& point) { return point.at("v"); },
                                   .type = "test.lollipop"}}});
    std::string const written = glz::write_json(node.json()).value_or(std::string{});
    CHECK(written.contains(R"("style":"test.lollipop")"));
    CHECK(refusal(R"({"vocab": "ui/1", "id": "a", "state": {"runs": {"init": {"lit": []}}}, "view": )" + written +
                  "}") == "loads");
}

// Mutation: leave the horizontal axis out of the logarithmic check of composed points (`test.origin` then draws), or
// leave composed bands out of it (`test.floor` then draws its band cut at the axis's lower end).
TEST_CASE("chart type: a composed position or band end at or below 0 on a logarithmic axis draws the fallback",
          "[ui][interpreter][chart][chart-type]") {
    REQUIRE(registered());
    struct Case {
        std::string_view style;
        std::string_view scale;
    };
    for (Case const& one : {Case{.style = "test.origin", .scale = R"(, "xScale": "log")"},
                            Case{.style = "test.floor", .scale = R"(, "yScale": "log")"}}) {
        INFO(one.style);
        std::string const style = std::format(R"(, "style": "{}")", one.style);
        std::string const series = std::format(R"({{ "points": {{ "lit": [ {{"x": 1, "v": 2}}, {{"x": 2, "v": 3}} ] }},
            "x": {{ "row": "x" }}, "y": {{ "row": "v" }} {} }})",
                                               style);
        std::string const plain = R"({ "points": { "lit": [ {"x": 1, "v": 2}, {"x": 2, "v": 3} ] },
            "x": { "row": "x" }, "y": { "row": "v" }, "joined": false })";
        Harness reference;
        auto const shown = reference.mount(chartOf(plain, one.scale));
        Harness h;
        auto const screen = h.mount(chartOf(series, one.scale));
        CHECK(prop(h, "series") == prop(reference, "series"));
        CHECK(prop(h, "bands") == prop(reference, "bands"));
        CHECK(reportedAt(h, "/view/series/0/style") ==
              fallbackReport(one.style, "it composes a value a logarithmic axis cannot hold"));
    }
}
