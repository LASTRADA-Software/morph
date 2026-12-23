// SPDX-License-Identifier: Apache-2.0

// A chart's bars: the room one position gives them is the least distance between two positions, and the axis holds
// half a slot beyond the outermost bar.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>

#include "ui_interpreter_support.hpp"

namespace {

using morph::ui::testing::Harness;

std::string chartOver(std::string_view series) {
    return std::format(R"({{"vocab":"ui/1","id":"bars",
      "view":{{"kind":"chart","testId":"chart","summary":"s","series":[{}]}}}})",
                       series);
}

std::string barSeries(std::string_view points, std::string_view label = "") {
    return std::format(R"({{{}"style":"bars","points":{{"lit":{}}},"x":{{"row":"x"}},"y":{{"row":"v"}}}})",
                       label.empty() ? std::string{} : std::format(R"("label":"{}",)", label), points);
}

std::string prop(Harness& h, std::string_view name) { return h.backend.prop(h.byTestId("Chart", "chart"), name); }

}  // namespace

TEST_CASE(
    "covd chart: a bar's room is the least distance between two bar positions, and the axis holds half of it beyond",
    "[ui][interpreter][chart][covd]") {
    struct Case {
        std::string_view positions;
        std::string_view slot;
        std::string_view range;
    };
    auto const [positions, slot, range] =
        GENERATE(Case{"[1,2,3]", "1", "[0.35,3.65]"}, Case{"[1,2,4]", "1", "[0.3,4.7]"},
                 Case{"[1,3,4]", "1", "[0.3,4.7]"},  // a later pair is nearer than the first
                 Case{"[1,1,2]", "1", "[0.4,2.6]"},  // two bars at one position leave no distance
                 Case{"[10,20,40]", "10", "[3,47]"}, Case{"[5]", "1", "[4.45,5.55]"});
    CAPTURE(positions);
    std::string points = "[";
    std::string_view rest = positions.substr(1, positions.size() - 2);
    while (!rest.empty()) {
        std::size_t const comma = rest.find(',');
        std::string_view const x = rest.substr(0, comma);
        points += (points.size() > 1 ? "," : "") + std::format(R"({{"x":{},"v":1}})", x);
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
    }
    points += "]";
    Harness h;
    auto const screen = h.mount(chartOver(barSeries(points)));
    CHECK(prop(h, "barSlot") == slot);
    CHECK(prop(h, "xRange") == range);
}

TEST_CASE("covd chart: a line's positions widen the axis a bar series is drawn on", "[ui][interpreter][chart][covd]") {
    Harness h;
    std::string const line =
        R"({"label":"Trend","points":{"lit":[{"x":0,"v":2},{"x":10,"v":3}]},"x":{"row":"x"},"y":{"row":"v"}})";
    auto const screen = h.mount(chartOver(barSeries(R"([{"x":4,"v":1},{"x":5,"v":2}])", "Bars") + "," + line));
    CHECK(prop(h, "barSlot") == "1");
    CHECK(prop(h, "xRange") == "[-1.05,11.05]");
}

TEST_CASE("covd chart: bars that hold no value leave the axis to the line", "[ui][interpreter][chart][covd]") {
    Harness h;
    auto const screen = h.mount(chartOver(barSeries(R"([{"x":1,"v":null},{"x":2,"v":null}])")));
    CHECK(prop(h, "barSlot") == "1");
}

// Mutation: a quantity positioned by its bare number (500 g then lies right of 1 kg).
TEST_CASE("covd chart: a quantity on the horizontal axis is placed in the unit of the first",
          "[ui][interpreter][chart][covd]") {
    Harness h;
    morph::ui::FormatContext format;
    format.units.insert_or_assign(
        "kg", morph::ui::UnitInfo{.canonical = "g",
                                  .toCanonical = morph::math::Rational{1000, morph::math::DecimalPlaces{0}}});
    h.session.setFormatting(format);
    auto const quantity = [](int amount, std::string_view unit) {
        return std::format(R"({{"num":{},"den":1,"dp":0,"unit":"{}"}})", amount, unit);
    };
    auto const screen = h.mount(std::format(
        R"({{"vocab":"ui/1","id":"axis","view":{{"kind":"chart","testId":"chart","summary":"s",
          "series":[{{"points":{{"lit":[{{"x":{},"v":1}},{{"x":{},"v":2}},{{"x":{},"v":3}},{{"x":7,"v":4}}]}},
                      "x":{{"row":"x"}},"y":{{"row":"v"}}}}],
          "xTicks":[{{"value":{{"lit":{}}}}}]}}}})",
        quantity(500, "g"), quantity(1, "kg"), quantity(2, "furlong"), quantity(1, "kg")));
    CHECK(prop(h, "xRange") == "[475,1025]");
    // The length and the bare number are no masses: each is left out, reported once for its place.
    std::size_t const unplaced =
        static_cast<std::size_t>(std::ranges::count_if(h.diagnostics, [](morph::ui::Refusal const& refusal) {
            return refusal.reason.contains("does not convert to the unit of the chart's first value");
        }));
    CHECK(unplaced == 1);
    CHECK(prop(h, "xTicks").contains("1000"));
}
