// SPDX-License-Identifier: Apache-2.0

// A chart's further series kinds: scatter, histogram, box and stacked bars. The loader's rules for each, what the
// lowering hands the backend (as the recording backend logs it), and the author builder.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <format>
#include <glaze/glaze.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/document.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
namespace author = morph::ui::author;
using ui::testing::Harness;

namespace {

// A chart whose series are @p series, written out, with @p extra keys on the chart.
std::string chartOf(std::string_view series, std::string_view extra = "") {
    return std::format(R"({{ "vocab": "ui/1", "id": "kinds",
      "view": {{ "kind": "chart", "testId": "chart", "summary": "s" {}, "series": [ {} ] }} }})",
                       extra, series);
}

// A series over no points with `y`, and @p extra keys.
std::string noPoints(std::string_view extra) {
    return std::format(R"({{ "points": {{ "lit": [] }}, "y": {{ "row": "v" }} {} }})", extra);
}

// The keys of a box series beside `y`.
constexpr std::string_view kBoxKeys =
    R"(, "style": "box", "low": {"row": "lo"}, "q1": {"row": "a"}, "q3": {"row": "b"}, "high": {"row": "hi"})";

std::string prop(Harness const& h, std::string_view name) {
    return h.backend.prop(h.byTestId("Chart", "chart"), name);
}

// How many reports carry @p text.
std::ptrdiff_t reported(Harness const& h, std::string_view text) {
    return std::ranges::count_if(h.diagnostics,
                                 [text](ui::Refusal const& refusal) { return refusal.reason.contains(text); });
}

// Why @p text is refused, as `path: reason`; `loads` when it is not.
std::string refusal(std::string const& text) {
    auto const loaded = ui::loadDocumentText(text);
    return loaded ? std::string{"loads"} : loaded.error().path + ": " + loaded.error().reason;
}

}  // namespace

// Mutation: accept any style name (`dots` then loads), or drop `scatter` from the closed set (it is then refused).
TEST_CASE("chart kinds: a series style is one of five, and every style but line is not joined",
          "[ui][document][chart]") {
    for (std::string_view const style : {"line", "bars", "histogram", "box", "scatter"}) {
        INFO(style);
        std::string extra = std::format(R"(, "style": "{}", "x": {{"row": "x"}})", style);
        if (style == "histogram") {
            extra += R"(, "xTo": {"row": "t"})";
        }
        if (style == "box") {
            extra += R"(, "low": {"row": "lo"}, "q1": {"row": "a"}, "q3": {"row": "b"}, "high": {"row": "hi"})";
        }
        CHECK(refusal(chartOf(noPoints(extra))) == "loads");
        CHECK(refusal(chartOf(noPoints(extra + R"(, "joined": false)"))) == "loads");
        if (style != "line") {
            CHECK(refusal(chartOf(noPoints(extra + R"(, "joined": true)"))) ==
                  std::format("/view/series/0/joined: a `{}` series is not joined", style));
        }
    }
    CHECK(refusal(chartOf(noPoints(R"(, "style": "dots")"))) ==
          "/view/series/0/style: a series `style` is `line`, `bars`, `scatter`, `histogram` or `box`");
    CHECK(refusal(chartOf(noPoints(R"(, "style": "Histogram")"))) ==
          "/view/series/0/style: a series `style` is `line`, `bars`, `scatter`, `histogram` or `box`");
}

// Mutation: drop the `x` check of a scatter series, or the `xTo` check of a histogram (each then loads).
TEST_CASE("chart kinds: scatter needs x, a histogram x and xTo, a box its four parts, and each key its own kind",
          "[ui][document][chart]") {
    CHECK(refusal(chartOf(noPoints(R"(, "style": "scatter")"))) ==
          "/view/series/0: a `scatter` series places its points by `x`");
    CHECK(refusal(chartOf(noPoints(R"(, "style": "histogram", "x": {"row": "x"})"))) ==
          "/view/series/0: a `histogram` series gives each bin's lower edge as `x` and its upper edge as `xTo`");
    CHECK(refusal(chartOf(noPoints(R"(, "style": "histogram", "xTo": {"row": "t"})"))) ==
          "/view/series/0: a `histogram` series gives each bin's lower edge as `x` and its upper edge as `xTo`");
    CHECK(refusal(chartOf(noPoints(R"(, "xTo": {"row": "t"})"))) ==
          "/view/series/0/xTo: `xTo` is read by a `histogram` series alone");
    CHECK(refusal(chartOf(
              noPoints(R"(, "style": "box", "low": {"row": "lo"}, "q1": {"row": "a"}, "q3": {"row": "b"})"))) ==
          "/view/series/0: a `box` series gives `low`, `q1`, `q3` and `high` beside `y`, its median");
    CHECK(refusal(chartOf(noPoints(R"(, "style": "bars", "q1": {"row": "a"})"))) ==
          "/view/series/0/q1: `q1` is read by a `box` series alone");
    CHECK(refusal(chartOf(noPoints(R"(, "high": {"row": "hi"})"))) ==
          "/view/series/0/high: `high` is read by a `box` series alone");
    // A box's literal parts ascend, each at or above the one before.
    CHECK(refusal(chartOf(R"({ "points": { "lit": [] }, "y": 2, "style": "box", "low": 1, "q1": 3, "q3": 4,
        "high": 5 })")) == "/view/series/0/y: a box's `low`, `q1`, `y`, `q3` and `high` ascend");
    CHECK(refusal(chartOf(R"({ "points": { "lit": [] }, "y": 1, "style": "box", "low": 1, "q1": 1, "q3": 1,
        "high": 1 })")) == "loads");
}

// Mutation: drop the count of histogram series (two then load), or the bars check beside a box.
TEST_CASE("chart kinds: at most one histogram and one box, never beside bars, and stacked needs two bars",
          "[ui][document][chart]") {
    auto const labelled = [](std::string_view label, std::string_view extra) {
        return std::format(R"({{ "label": "{}", "points": {{ "lit": [] }}, "y": {{ "row": "v" }},
            "x": {{ "row": "x" }} {} }})",
                           label, extra);
    };
    std::string const histogram = R"(, "style": "histogram", "xTo": {"row": "t"})";
    CHECK(refusal(chartOf(labelled("a", histogram) + "," + labelled("fit", ""))) == "loads");
    CHECK(refusal(chartOf(labelled("a", histogram) + "," + labelled("b", histogram))) ==
          "/view/series/1/style: a chart draws at most one `histogram` series");
    CHECK(refusal(chartOf(labelled("a", histogram) + "," + labelled("b", R"(, "style": "bars")"))) ==
          "/view/series/0/style: a `histogram` series is not drawn beside `bars` series");
    CHECK(refusal(chartOf(labelled("a", kBoxKeys) + "," + labelled("out", R"(, "style": "scatter")"))) == "loads");
    CHECK(refusal(chartOf(labelled("a", kBoxKeys) + "," + labelled("b", kBoxKeys))) ==
          "/view/series/1/style: a chart draws at most one `box` series");
    CHECK(refusal(chartOf(labelled("a", R"(, "style": "bars")") + "," + labelled("b", kBoxKeys))) ==
          "/view/series/1/style: a `box` series is not drawn beside `bars` or `histogram` series");
    std::string const bars = R"(, "style": "bars")";
    CHECK(refusal(chartOf(labelled("a", bars) + "," + labelled("b", bars), R"(, "stacked": true)")) == "loads");
    CHECK(refusal(chartOf(labelled("a", bars) + "," + labelled("b", ""), R"(, "stacked": true)")) ==
          "/view/stacked: `stacked` stacks two or more `bars` series");
    CHECK(refusal(chartOf(labelled("a", bars), R"(, "stacked": false)")) == "loads");
}

// Mutation: let a histogram onto a log axis (it then loads), or skip the box parts in the log check.
TEST_CASE("chart kinds: a histogram is drawn on linear axes, and a box on a log axis holds parts above 0",
          "[ui][document][chart]") {
    CHECK(refusal(chartOf(noPoints(R"(, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "t"})"),
                          R"(, "yScale": "log")")) ==
          "/view/series/0/style: a `histogram` series is drawn on linear axes");
    CHECK(refusal(chartOf(noPoints(R"(, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "t"})"),
                          R"(, "xScale": "log")")) ==
          "/view/series/0/style: a `histogram` series is drawn on linear axes");
    CHECK(refusal(chartOf(noPoints(kBoxKeys), R"(, "yScale": "log")")) == "loads");
    CHECK(refusal(chartOf(R"({ "points": { "lit": [] }, "y": 2, "style": "box", "low": 0, "q1": 1, "q3": 3,
        "high": 4 })",
                          R"(, "yScale": "log")")) == "/view/series/0/low: a logarithmic axis holds values above 0");
}

// Mutation: join a scatter series (it then records `true`), or sort its points (the order then changes).
TEST_CASE("chart kinds: a scatter series lowers to unjoined points in document order", "[ui][interpreter][chart]") {
    Harness h;
    auto const screen = h.mount(chartOf(R"({ "points": { "lit": [ {"x": 3, "v": 1}, {"x": 1, "v": 2} ] },
        "x": { "row": "x" }, "y": { "row": "v" }, "style": "scatter" })"));
    CHECK(prop(h, "series") == "[;false;[@3,1;;|@1,2;;]]");
    CHECK(prop(h, "barSlot") == "0");
}

// Mutation: drop the overlap check (the bin from 12 is then kept), or leave the bins' upper edges out of the
// horizontal axis (it then ends at 15.75).
TEST_CASE("chart kinds: a histogram's bins reach the backend with both edges, and bad bins are left out, reported",
          "[ui][interpreter][chart]") {
    Harness h;
    auto const screen = h.mount(chartOf(R"({ "points": { "lit": [
        {"x": 0, "t": 5, "v": 2}, {"x": 5, "t": 10, "v": 4}, {"x": 10, "t": 15, "v": 1},
        {"x": 12, "t": 20, "v": 1}, {"x": 20, "t": 20, "v": 1}, {"x": 20, "t": 25, "v": -1},
        {"x": 15, "t": 20, "v": 3}, {"x": 20, "t": null, "v": 3} ] },
        "x": { "row": "x" }, "xTo": { "row": "t" }, "y": { "row": "v" }, "style": "histogram" })"));
    CHECK(prop(h, "series") == "[;false;[@0..5,2;;|@5..10,4;;|@10..15,1;;|@15..20,3;;];histogram]");
    // The edges 0 to 20, padded by 5 %; the value axis from the baseline, padded above alone.
    CHECK(prop(h, "xRange") == "[-1,21]");
    CHECK(prop(h, "yRange") == "[0,4.2]");
    CHECK(prop(h, "yTicks") == "[0@0,2@2,4@4]");
    CHECK(prop(h, "barSlot") == "0");
    CHECK(reported(h, "a histogram's bins ascend without overlapping") == 1);
    CHECK(reported(h, "a histogram bin's `x` is below its `xTo`") == 1);
    CHECK(reported(h, "a histogram bin's `y` is not below 0") == 1);
    CHECK(h.diagnostics.size() == 3);
}

// Mutation: leave the whiskers out of the value axis (it then spans the medians alone), or keep a box whose parts do
// not ascend (it then records at index 2).
TEST_CASE("chart kinds: a box series carries its five numbers, a slot, and a gap for a missing part",
          "[ui][interpreter][chart]") {
    Harness h;
    auto const screen = h.mount(chartOf(std::string{R"({ "points": { "lit": [
        {"lo": 1, "a": 2, "m": 3, "b": 4, "hi": 5}, {"lo": 2, "a": 3, "m": 5, "b": 6, "hi": 9},
        {"lo": 5, "a": 4, "m": 5, "b": 6, "hi": 7}, {"lo": null, "a": 3, "m": 4, "b": 5, "hi": 6} ] },
        "y": { "row": "m" })"} + std::string{kBoxKeys} +
                                        "}"));
    CHECK(prop(h, "series") == "[;false;[@0,3{1/2/4/5};;|@1,5{2/3/6/9};;|@3,gap;;];box]");
    CHECK(prop(h, "barSlot") == "1");
    CHECK(prop(h, "xRange") == "[-0.7,3.7]");
    CHECK(prop(h, "yRange") == "[0.6,9.4]");
    CHECK(reported(h, "a box's `low`, `q1`, `y`, `q3` and `high` ascend") == 1);
}

// Mutation: clip a box by its median alone (it is then not marked `↑`).
TEST_CASE("chart kinds: a box beyond a fixed end is clamped to it and clipped by its whisker",
          "[ui][interpreter][chart]") {
    Harness h;
    auto const screen = h.mount(chartOf(std::string{R"({ "points": { "lit": [
        {"lo": 1, "a": 2, "m": 3, "b": 4, "hi": 5}, {"lo": 2, "a": 3, "m": 5, "b": 6, "hi": 9} ] },
        "y": { "row": "m" })"} + std::string{kBoxKeys} +
                                            "}",
                                        R"(, "yMin": 0, "yMax": 8)"));
    CHECK(prop(h, "series") == "[;false;[@0,3{1/2/4/5};;|@1,5{2/3/6/8}↑;;];box]");
}

// Mutation: stack every value upward (B's negative bar at 3 then starts at A's end, 1), or stack in reverse series
// order (B's bars then start at 0).
TEST_CASE("chart kinds: stacked bars stand on one another in series order, negatives below, a gap adds nothing",
          "[ui][interpreter][chart]") {
    Harness h;
    auto const screen = h.mount(chartOf(R"(
        { "label": "A", "points": { "lit": [ {"v": 2}, {"v": -1}, {"v": 3}, {"v": 1} ] }, "y": { "row": "v" }, "style": "bars" },
        { "label": "B", "points": { "lit": [ {"v": 3}, {"v": -2}, {"v": null}, {"v": -2} ] }, "y": { "row": "v" },
          "style": "bars" })",
                                        R"(, "stacked": true)"));
    CHECK(
        prop(h, "series") ==
        "[A;false;[@0,0..2;;|@1,0..-1;;|@2,0..3;;|@3,0..1;;];bars,B;false;[@0,2..5;;|@1,-1..-3;;|@2,gap;;|@3,0..-2;;];"
        "bars]");
    CHECK(prop(h, "stacked") == "true");
    CHECK(prop(h, "barSlot") == "1");
    CHECK(prop(h, "yRange") == "[-3.4,5.4]");
    CHECK(prop(h, "xRange") == "[-0.7,3.7]");
}

// Mutation: log `stacked` whatever its value (a side-by-side chart then logs `false`).
TEST_CASE("chart kinds: bars side by side log no stacked key, and keep growing from the baseline",
          "[ui][interpreter][chart]") {
    Harness h;
    auto const screen = h.mount(chartOf(R"(
        { "label": "A", "points": { "lit": [ {"v": 2} ] }, "y": { "row": "v" }, "style": "bars" },
        { "label": "B", "points": { "lit": [ {"v": 3} ] }, "y": { "row": "v" }, "style": "bars" })"));
    CHECK(prop(h, "series") == "[A;false;[@0,2;;];bars,B;false;[@0,3;;];bars]");
    CHECK(prop(h, "stacked").empty());
}

// Mutation: let a stack's sum saturate rather than fail (the series then records a clamp).
TEST_CASE("chart kinds: a stack whose sum overflows draws nothing, reported once", "[ui][interpreter][chart]") {
    Harness h;
    auto const screen = h.mount(chartOf(R"(
        { "label": "A", "points": { "lit": [ {"v": 9223372036854775807} ] }, "y": { "row": "v" }, "style": "bars" },
        { "label": "B", "points": { "lit": [ {"v": 9223372036854775807} ] }, "y": { "row": "v" }, "style": "bars" })",
                                        R"(, "stacked": true)"));
    CHECK(prop(h, "series") == "[]");
    CHECK(prop(h, "summary") == "s");
    CHECK(reported(h, "overflow its arithmetic") == 1);
}

// Mutation: leave `xTo` or the box keys out of the builder (the loader then refuses the series), or write `stacked`
// when false (the plain chart then carries it).
TEST_CASE("chart kinds: the author builder writes each kind's keys and stacked, and the loader takes them",
          "[ui][author][chart]") {
    auto const at = [](char const* key) { return [key](author::AnyHandle const& point) { return point.at(key); }; };
    auto const loads = [](author::Node const& node) {
        std::string const written = glz::write_json(node.json()).value_or(std::string{});
        return std::pair{written, refusal(R"({"vocab": "ui/1", "id": "a", "state": {"runs": {"init": {"lit": []}}},
            "view": )" + written + "}")};
    };
    auto const [histogram, histogramLoads] = loads(
        author::chart({.summary = "s",
                       .series = {{.label = "bins",
                                   .points = author::ref("runs"),
                                   .y = at("n"),
                                   .x = at("from"),
                                   .xTo = at("to"),
                                   .style = author::SeriesStyle::Histogram},
                                  {.label = "fit", .points = author::ref("runs"), .y = at("f"), .x = at("from")}}}));
    CHECK(histogramLoads == "loads");
    CHECK(histogram.contains(R"("xTo":{"row":"to"},"style":"histogram")"));
    CHECK_FALSE(histogram.contains("stacked"));
    auto const [box, boxLoads] = loads(author::chart({.summary = "s",
                                                      .series = {{.points = author::ref("runs"),
                                                                  .y = at("m"),
                                                                  .low = at("lo"),
                                                                  .q1 = at("a"),
                                                                  .q3 = at("b"),
                                                                  .high = at("hi"),
                                                                  .style = author::SeriesStyle::Box}}}));
    CHECK(boxLoads == "loads");
    CHECK(box.contains(R"("low":{"row":"lo"},"q1":{"row":"a"},"q3":{"row":"b"},"high":{"row":"hi"},"style":"box")"));
    auto const [stacked, stackedLoads] = loads(author::chart(
        {.summary = "s",
         .series = {{.label = "a", .points = author::ref("runs"), .y = at("a"), .style = author::SeriesStyle::Bars},
                    {.label = "b", .points = author::ref("runs"), .y = at("b"), .style = author::SeriesStyle::Bars}},
         .stacked = true}));
    CHECK(stackedLoads == "loads");
    CHECK(stacked.ends_with(R"("stacked":true})"));
    auto const [scatter, scatterLoads] = loads(author::chart({.summary = "s",
                                                              .series = {{.points = author::ref("runs"),
                                                                          .y = at("v"),
                                                                          .x = at("x"),
                                                                          .joined = false,
                                                                          .style = author::SeriesStyle::Scatter}}}));
    CHECK(scatterLoads == "loads");
    CHECK(scatter.contains(R"("joined":false,"style":"scatter")"));
}
