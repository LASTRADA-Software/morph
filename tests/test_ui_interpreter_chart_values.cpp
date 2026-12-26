// SPDX-License-Identifier: Apache-2.0

// What a chart draws and reports when the values its parts read are not the ones it can place: absent, zero and below,
// text, days, amounts of another unit.

#include <catch2/catch_test_macros.hpp>
#include <initializer_list>
#include <morph/ui/document.hpp>
#include <morph/ui/interpreter.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "ui_interpreter_support.hpp"

namespace {

namespace ui = morph::ui;
using ui::testing::Harness;

constexpr std::string_view kState = R"("state": {
    "none": {"init": null}, "zero": {"init": 0}, "neg": {"init": -1}, "ten": {"init": 10}, "word": {"init": "word"},
    "day": {"init": "2026-07-05"}, "flag": {"init": true},
    "mass": {"init": {"lit": {"num": 5, "den": 1, "dp": 0, "unit": "g"}}},
    "volt": {"init": {"lit": {"num": 5, "den": 1, "dp": 0, "unit": "V"}}},
    "rows": {"init": {"lit": [
        {"x": 1, "to": 10, "y": 10, "neg": -2, "lo": 1, "q1": 10, "q3": 10, "hi": 100, "d": "2026-07-01", "m": 1,
         "none": null, "flag": true, "tone": "warn", "w": {"num": 10, "den": 1, "dp": 0, "unit": "g"}},
        {"x": 100, "to": 1000, "y": 100, "neg": -4, "lo": 10, "q1": 100, "q3": 100, "hi": 1000, "d": "2026-07-09",
         "m": "2026-07-09", "none": null, "flag": false, "tone": "err",
         "w": {"num": 100, "den": 1, "dp": 0, "unit": "g"}}]}}},)";

// What the chart of @p view recorded for the parts it names, then what was reported.
std::string outcomeOf(std::string_view view) {
    Harness h;
    ui::FormatContext format;
    for (std::string_view const unit : {"g", "V"}) {
        format.units.insert_or_assign(std::string{unit}, ui::UnitInfo{.canonical = std::string{unit}});
    }
    h.session.setFormatting(format);
    std::string text = R"({"vocab": "ui/1", "id": "c", )";
    text += kState;
    text += R"("view": {"kind": "chart", "testId": "chart", "summary": "s", )";
    text += view;
    text += "}}";
    if (auto const loaded = ui::loadDocumentText(text, ui::LoadOptions{.catalog = h.catalog}); !loaded) {
        return "refused | " + loaded.error().path + ": " + loaded.error().reason;
    }
    auto const screen = h.mount(text);
    int const chart = h.byTestId("Chart", "chart");
    std::string said;
    for (std::string_view const part : {"lines", "yTicks", "xTicks", "xLines", "bands", "yMin", "yMax", "points"}) {
        if (view.contains("\"" + std::string{part} + "\"")) {
            bool const whole = part == "points";
            bool const end = part.starts_with("yM");
            std::string shown{part};
            if (whole) {
                shown = "series";
            } else if (end) {
                shown = "yRange";
            }
            said += shown + "=" + h.backend.prop(chart, shown) + " ";
        }
    }
    for (auto const& refusal : h.diagnostics) {
        said += "| " + refusal.path + ": " + refusal.reason;
    }
    return said;
}

// A chart's view and what comes of it.
using Pair = std::pair<std::string_view, std::string_view>;

void checkEach(std::initializer_list<Pair> pairs) {
    for (auto const& [view, outcome] : pairs) {
        INFO(view);
        CHECK(outcomeOf(view) == outcome);
    }
}

}  // namespace

// Mutation: in `chartYTicks`, keep a second tick of one value.
TEST_CASE("chart values: a mark on the value axis", "[ui][interpreter][chart]") {
    checkEach({
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[word@0;neutral;solid] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/tone: a chart tone is "
         "neutral, info, ok, warn or err; this one marks nothing"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "neg"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[word@-1;neutral;solid] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/tone: a chart tone is "
         "neutral, info, ok, warn or err; this one marks nothing"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[word@10;neutral;solid] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/tone: a chart tone is "
         "neutral, info, ok, warn or err; this one marks nothing"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "volt"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "none"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "zero"}, "label": {"ref": "ten"}}])",
         "yTicks=[10@0] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "neg"}, "label": {"ref": "ten"}}])",
         "yTicks=[10@-1] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "ten"}, "label": {"ref": "ten"}}])",
         "yTicks=[10@10] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "word"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/yTicks/0/value: a chart value is a number or a "
         "quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "day"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/yTicks/0/value: a chart value is a number or a "
         "quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "mass"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/yTicks/0/value: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "volt"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/yTicks/0/value: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "flag"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/yTicks/0/value: a chart value is a number or a "
         "quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/value: a logarithmic axis holds numbers above 0; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "neg"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/value: a logarithmic axis holds numbers above 0; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[word@1;neutral;solid] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/tone: a chart tone is neutral, "
         "info, ok, warn or err; this one marks nothing"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/value: a chart value does not convert to the unit "
         "of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "volt"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/value: a chart value does not convert to the unit "
         "of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "lines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "word"}}])",
         "lines=[] series=[;true;[@0,1;;|@1,2;;]] | /view/lines/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "none"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "zero"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] | /view/yTicks/0/value: a logarithmic axis holds numbers above 0; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "neg"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] | /view/yTicks/0/value: a logarithmic axis holds numbers above 0; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "ten"}, "label": {"ref": "ten"}}])",
         "yTicks=[10@1] series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "word"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] | /view/yTicks/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "day"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] | /view/yTicks/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "mass"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] | /view/yTicks/0/value: a chart value does not convert to the unit "
         "of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "volt"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] | /view/yTicks/0/value: a chart value does not convert to the unit "
         "of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yTicks": [{"value": {"ref": "flag"}, "label": {"ref": "ten"}}])",
         "yTicks=[] series=[;true;[@0,1;;|@1,2;;]] | /view/yTicks/0/value: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "ten"}}, {"value": {"ref": "ten"}}])",
         "yTicks=[10@10] series=[;true;[@0,10;;|@1,100;;]] | /view/yTicks/1/value: a chart's ticks list each value "
         "once; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "ten"}}, {"value": {"ref": "zero"}}])",
         "yTicks=[0@0,10@10] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": {"ref": "none"}}, {"value": {"ref": "none"}}])",
         "yTicks=[] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "none"}}], "lines": [{"value": {"ref": "none"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "zero"}}], "lines": [{"value": {"ref": "zero"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value does not convert "
         "to the unit of the chart's first value; it is left out| /view/yTicks/0/value: a chart value does not "
         "convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "neg"}}], "lines": [{"value": {"ref": "neg"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value does not convert "
         "to the unit of the chart's first value; it is left out| /view/yTicks/0/value: a chart value does not "
         "convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "ten"}}], "lines": [{"value": {"ref": "ten"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value does not convert "
         "to the unit of the chart's first value; it is left out| /view/yTicks/0/value: a chart value does not "
         "convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "word"}}], "lines": [{"value": {"ref": "word"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value is a number or a "
         "quantity; this one is left out| /view/yTicks/0/value: a chart value is a number or a quantity; this one is "
         "left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "day"}}], "lines": [{"value": {"ref": "day"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value is a number or a "
         "quantity; this one is left out| /view/yTicks/0/value: a chart value is a number or a quantity; this one is "
         "left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "mass"}}], "lines": [{"value": {"ref": "mass"}}])",
         "lines=[5@5;neutral;solid] yTicks=[5@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "volt"}}], "lines": [{"value": {"ref": "volt"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value does not convert "
         "to the unit of the chart's first value; it is left out| /view/yTicks/0/value: a chart value does not "
         "convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "w"}}], "yTicks": [{"value": {"ref": "flag"}}], "lines": [{"value": {"ref": "flag"}}])",
         "lines=[] yTicks=[] series=[;true;[@0,10;;|@1,100;;]] | /view/lines/0/value: a chart value is a number or a "
         "quantity; this one is left out| /view/yTicks/0/value: a chart value is a number or a quantity; this one is "
         "left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "none"}}])",
         "yTicks=[@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "zero"}}])",
         "yTicks=[0@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "neg"}}])",
         "yTicks=[-1@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "ten"}}])",
         "yTicks=[10@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "word"}}])",
         "yTicks=[word@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "day"}}])",
         "yTicks=[2026-07-05@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "mass"}}])",
         "yTicks=[5 g@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "volt"}}])",
         "yTicks=[5 V@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yTicks": [{"value": 5, "label": {"ref": "flag"}}])",
         "yTicks=[true@5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": 5, "tone": "warn"}])",
         "lines=[5@5;warn;solid] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "lines": [{"value": 5, "tone": {"ref": "none"}}])",
         "lines=[5@5;neutral;solid] series=[;true;[@0,10;;|@1,100;;]] "},
    });
}

// Mutation: in `chartBands`, draw a band that ends where it begins.
TEST_CASE("chart values: a band", "[ui][interpreter][chart]") {
    checkEach({
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "zero"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands=[word@0..10;warn] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "ten"}, "to": {"ref": "zero"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] | /view/bands/0: a band's `from` is below its `to`; this one is "
         "not drawn"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "ten"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] | /view/bands/0: a band's `from` is below its `to`; this one is "
         "not drawn"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "none"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "ten"}, "to": {"ref": "none"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "neg"}, "to": {"ref": "zero"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands=[word@-1..0;warn] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "word"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] | /view/bands/0/from: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "ten"}, "to": {"ref": "day"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] | /view/bands/0/to: a chart value is a number or a quantity; this "
         "one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "ten"}, "to": {"ref": "mass"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] | /view/bands/0/to: a chart value does not convert to the unit of "
         "the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "bands": [{"from": {"ref": "flag"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,10;;|@1,100;;]] | /view/bands/0/from: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "zero"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0/from: a logarithmic axis holds numbers above 0; this "
         "one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "ten"}, "to": {"ref": "zero"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0/to: a logarithmic axis holds numbers above 0; this "
         "one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "ten"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0: a band's `from` is below its `to`; this one is not "
         "drawn"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "none"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "ten"}, "to": {"ref": "none"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "neg"}, "to": {"ref": "zero"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0/from: a logarithmic axis holds numbers above 0; this "
         "one is left out| /view/bands/0/to: a logarithmic axis holds numbers above 0; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "word"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0/from: a chart value is a number or a quantity; this "
         "one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "ten"}, "to": {"ref": "day"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0/to: a chart value is a number or a quantity; this one "
         "is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "ten"}, "to": {"ref": "mass"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0/to: a chart value does not convert to the unit of the "
         "chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "bands": [{"from": {"ref": "flag"}, "to": {"ref": "ten"}, "label": {"ref": "word"}, "tone": "warn"}])",
         "bands= series=[;true;[@0,1;;|@1,2;;]] | /view/bands/0/from: a chart value is a number or a quantity; this "
         "one is left out"},
    });
}

// Mutation: in `chartXMarks`, take a position of 0 or below on a logarithmic axis.
TEST_CASE("chart values: a mark on the horizontal axis", "[ui][interpreter][chart]") {
    checkEach(
        {
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@0;neutral;solid] series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@10;neutral;solid] series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/xLines/0/value: without `x`, a chart's x ticks and x "
             "lines are numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/xLines/0/value: without `x`, a chart's x ticks and x "
             "lines are numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/xLines/0/value: without `x`, a chart's x ticks and x "
             "lines are numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@5;neutral;solid] series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "none"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "zero"}, "label": {"ref": "word"}}])",
             "xTicks=[word@0] series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "ten"}, "label": {"ref": "word"}}])",
             "xTicks=[word@10] series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "word"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/xTicks/0/value: without `x`, a chart's x ticks and x "
             "lines are numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "day"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/xTicks/0/value: without `x`, a chart's x ticks and x "
             "lines are numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "flag"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/xTicks/0/value: without `x`, a chart's x ticks and x "
             "lines are numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "mass"}, "label": {"ref": "word"}}])",
             "xTicks=[word@5] series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@0;neutral;solid] series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@10;neutral;solid] series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@1,10;;|@100,100;;]] | /view/xLines/0/value: a chart's `x` is a number, a date "
             "or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@1,10;;|@100,100;;]] | /view/xLines/0/value: a chart's `x` is a number, a date "
             "or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@1,10;;|@100,100;;]] | /view/xLines/0/value: a chart value does not convert to "
             "the unit of the chart's first value; it is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "none"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "zero"}, "label": {"ref": "word"}}])",
             "xTicks=[word@0] series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "ten"}, "label": {"ref": "word"}}])",
             "xTicks=[word@10] series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "word"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@1,10;;|@100,100;;]] | /view/xTicks/0/value: a chart's `x` is a number, a date "
             "or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "day"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "flag"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@1,10;;|@100,100;;]] | /view/xTicks/0/value: a chart's `x` is a number, a date "
             "or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "mass"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@1,10;;|@100,100;;]] | /view/xTicks/0/value: a chart value does not convert to "
             "the unit of the chart's first value; it is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@2,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@2,100;;]] | /view/xLines/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@1;neutral;solid] series=[;true;[@0,10;;|@2,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@2,100;;]] | /view/xLines/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@2,100;;]] | /view/xLines/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@2,100;;]] | /view/xLines/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@2,100;;]] | /view/xLines/0/value: a chart value does not convert to the "
             "unit of the chart's first value; it is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "none"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@2,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "zero"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@2,100;;]] | /view/xTicks/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "ten"}, "label": {"ref": "word"}}])",
             "xTicks=[word@1] series=[;true;[@0,10;;|@2,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "word"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@2,100;;]] | /view/xTicks/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "day"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@2,100;;]] | /view/xTicks/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "flag"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@2,100;;]] | /view/xTicks/0/value: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "mass"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@2,100;;]] | /view/xTicks/0/value: a chart value does not convert to the "
             "unit of the chart's first value; it is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] | /view/xLines/0/value: a chart's `x` "
             "is a number, a date or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@1783209600000;neutral;solid] series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] | /view/xLines/0/value: a chart's `x` "
             "is a number, a date or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "none"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "zero"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "ten"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "word"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] | /view/xTicks/0/value: a chart's `x` "
             "is a number, a date or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "day"}, "label": {"ref": "word"}}])",
             "xTicks=[word@1783209600000] series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "flag"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] | /view/xTicks/0/value: a chart's `x` "
             "is a number, a date or an instant; this point is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "mass"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xLines/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@1;neutral;solid] series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xLines/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xLines/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xLines/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xLines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@0.6989700043360189;neutral;solid] series=[;true;[]] | /view/series/0/x: a logarithmic axis "
             "holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "none"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "zero"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xTicks/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "ten"}, "label": {"ref": "word"}}])",
             "xTicks=[word@1] series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this "
             "one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "word"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xTicks/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "day"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xTicks/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "flag"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is "
             "left out| /view/xTicks/0/value: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log", "xTicks": [{"value": {"ref": "mass"}, "label": {"ref": "word"}}])",
             "xTicks=[word@0.6989700043360189] series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers "
             "above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/xLines/0/value: a chart's `x` is a number, a date or "
             "an instant; this point is left out| /view/series: a chart's `x` values are all numbers or all dates and "
             "instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/xLines/0/value: a chart's `x` is a number, a date or "
             "an instant; this point is left out| /view/series: a chart's `x` values are all numbers or all dates and "
             "instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[@0,10;;|@1,100;;]] | /view/xLines/0/value: a chart value does not convert to the "
             "unit of the chart's first value; it is left out| /view/series: a chart's `x` values are all numbers or "
             "all dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "none"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "zero"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "ten"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "word"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/xTicks/0/value: a chart's `x` is a number, a date or "
             "an instant; this point is left out| /view/series: a chart's `x` values are all numbers or all dates and "
             "instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "day"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "flag"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/xTicks/0/value: a chart's `x` is a number, a date or "
             "an instant; this point is left out| /view/series: a chart's `x` values are all numbers or all dates and "
             "instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "mass"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/xTicks/0/value: a chart value does not convert to the "
             "unit of the chart's first value; it is left out| /view/series: a chart's `x` values are all numbers or "
             "all dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "none"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] "},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "zero"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@0;neutral;solid] series=[;true;[]] "},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "ten"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@10;neutral;solid] series=[;true;[]] "},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "word"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/xLines/0/value: without `x`, a chart's x ticks and x lines are "
             "numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "day"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/xLines/0/value: without `x`, a chart's x ticks and x lines are "
             "numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "flag"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines= series=[;true;[]] | /view/xLines/0/value: without `x`, a chart's x ticks and x lines are "
             "numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xLines": [{"value": {"ref": "mass"}, "label": {"ref": "word"}, "tone": {"ref": "none"}}])",
             "xLines=[word@5;neutral;solid] series=[;true;[]] "},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "none"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] "},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "zero"}, "label": {"ref": "word"}}])",
             "xTicks=[word@0] series=[;true;[]] "},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "ten"}, "label": {"ref": "word"}}])",
             "xTicks=[word@10] series=[;true;[]] "},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "word"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/xTicks/0/value: without `x`, a chart's x ticks and x lines are "
             "numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "day"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/xTicks/0/value: without `x`, a chart's x ticks and x lines are "
             "numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "flag"}, "label": {"ref": "word"}}])",
             "xTicks= series=[;true;[]] | /view/xTicks/0/value: without `x`, a chart's x ticks and x lines are "
             "numbers, the points' indexes; this one is left out"},
            {R"("series": [{"points": {"lit": []}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "mass"}, "label": {"ref": "word"}}])",
             "xTicks=[word@5] series=[;true;[]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "ten"}}, {"value": {"ref": "ten"}}])",
             "xTicks=[10@10] series=[;true;[@1,10;;|@100,100;;]] | /view/xTicks/1/value: a chart's ticks list each "
             "value once; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "zero"}}, {"value": {"ref": "ten"}}])",
             "xTicks=[0@0,10@10] series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "day"}}, {"value": {"ref": "day"}}])",
             "xTicks=[2026-07-05@1783209600000] series=[;true;[@1.782864e+12,10;;|@1783555200000,100;;]] | "
             "/view/xTicks/1/value: a chart's ticks list each value once; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xTicks": [{"value": {"ref": "day"}}, {"value": {"ref": "ten"}}])",
             "xTicks= series=[;true;[@0,10;;|@1,100;;]] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
        });
}

// Mutation: in `chartFixedRange`, take an end a logarithmic axis cannot hold.
TEST_CASE("chart values: the ends of the value axis", "[ui][interpreter][chart]") {
    checkEach({
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}])", "series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "none"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "zero"})",
         "yRange=[0,104.5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "neg"})",
         "yRange=[-1,104.5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "ten"})",
         "yRange=[10,104.5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "word"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "day"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "mass"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "volt"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "flag"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "none"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "zero"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: `yMin` is not below `yMax`; the chart "
         "takes its range from its values"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "neg"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: `yMin` is not below `yMax`; the chart "
         "takes its range from its values"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "ten"})",
         "yRange=[5.5,10] series=[;true;[@0,10;;|@1,10↑;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "word"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMax: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "day"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMax: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "mass"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMax: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "volt"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMax: a chart value does not convert to the "
         "unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMax": {"ref": "flag"})",
         "yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMax: a chart value is a number or a quantity; "
         "this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "ten"}, "yMax": {"ref": "zero"})",
         "yRange=[5.5,104.5] yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: `yMin` is not below "
         "`yMax`; the chart takes its range from its values"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "zero"}, "yMax": {"ref": "ten"})",
         "yRange=[0,10] yRange=[0,10] series=[;true;[@0,10;;|@1,10↑;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yMin": {"ref": "ten"}, "yMax": {"ref": "ten"})",
         "yRange=[5.5,104.5] yRange=[5.5,104.5] series=[;true;[@0,10;;|@1,100;;]] | /view/yMin: `yMin` is not below "
         "`yMax`; the chart takes its range from its values"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log")",
         "series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "none"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "zero"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: `yMin` and "
         "`yMax` on a logarithmic axis are above 0"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "neg"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: `yMin` and "
         "`yMax` on a logarithmic axis are above 0"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "ten"})",
         "yRange=[1,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "word"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: a chart value "
         "is a number or a quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "day"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: a chart value "
         "is a number or a quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "mass"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: a chart value "
         "does not convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "volt"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: a chart value "
         "does not convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "flag"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: a chart value "
         "is a number or a quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "none"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "zero"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: `yMin` and "
         "`yMax` on a logarithmic axis are above 0"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "neg"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: `yMin` and "
         "`yMax` on a logarithmic axis are above 0"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "ten"})",
         "yRange=[0.6989700043360189,1] series=[;true;[@0,1;;|@1,1↑;;]] "},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "word"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMax: a chart value "
         "is a number or a quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "day"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMax: a chart value "
         "is a number or a quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "mass"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMax: a chart value "
         "does not convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "volt"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMax: a chart value "
         "does not convert to the unit of the chart's first value; it is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMax": {"ref": "flag"})",
         "yRange=[0.6989700043360189,2.3010299956639813] series=[;true;[@0,1;;|@1,2;;]] | /view/yMax: a chart value "
         "is a number or a quantity; this one is left out"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "ten"}, "yMax": {"ref": "zero"})",
         "yRange=[0.6989700043360189,2.3010299956639813] yRange=[0.6989700043360189,2.3010299956639813] "
         "series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: `yMin` and `yMax` on a logarithmic axis are above 0"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "zero"}, "yMax": {"ref": "ten"})",
         "yRange=[0.6989700043360189,2.3010299956639813] yRange=[0.6989700043360189,2.3010299956639813] "
         "series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: `yMin` and `yMax` on a logarithmic axis are above 0"},
        {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}}], "yScale": "log", "yMin": {"ref": "ten"}, "yMax": {"ref": "ten"})",
         "yRange=[0.6989700043360189,2.3010299956639813] yRange=[0.6989700043360189,2.3010299956639813] "
         "series=[;true;[@0,1;;|@1,2;;]] | /view/yMin: `yMin` is not below `yMax`; the chart takes its range from its "
         "values"},
    });
}

// Mutation: in `chartBox`, draw a box whose ends do not ascend.
TEST_CASE("chart values: points a series cannot draw", "[ui][interpreter][chart]") {
    checkEach(
        {
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}])",
             "series=[b;false;[@0,10{1/10/10/100};;|@1,100{10/100/100/1000};;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yScale": "log")",
             "series=[b;false;[@0,1{0/1/1/2};;|@1,2{1/2/2/3};;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMin": {"ref": "ten"})",
             "yRange=[10,1049.95] series=[b;false;[@0,10{10/10/10/100}↓;;|@1,100{10/100/100/1000};;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMax": {"ref": "ten"})",
             "yRange=[-48.95,10] series=[b;false;[@0,10{1/10/10/10}↑;;|@1,10{10/10/10/10}↑;;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "hi"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "lo"}}])",
             "series=[b;false;[];box] | /view/series/0/y: a box's `low`, `q1`, `y`, `q3` and `high` ascend; this box "
             "is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "hi"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "lo"}}], "yScale": "log")",
             "series=[b;false;[];box] | /view/series/0/y: a box's `low`, `q1`, `y`, `q3` and `high` ascend; this box "
             "is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "hi"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "lo"}}], "yMin": {"ref": "ten"})",
             "yRange=[0,1] series=[b;false;[];box] | /view/series/0/y: a box's `low`, `q1`, `y`, `q3` and `high` "
             "ascend; this box is left out| /view/yMin: `yMin` is not below `yMax`; the chart takes its range from "
             "its values"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "hi"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "lo"}}], "yMax": {"ref": "ten"})",
             "yRange=[0,10] series=[b;false;[];box] | /view/series/0/y: a box's `low`, `q1`, `y`, `q3` and `high` "
             "ascend; this box is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "none"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}])",
             "series=[b;false;[@0,gap;;|@1,gap;;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "none"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yScale": "log")",
             "series=[b;false;[@0,gap;;|@1,gap;;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "none"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMin": {"ref": "ten"})",
             "yRange=[0,1] series=[b;false;[@0,gap;;|@1,gap;;];box] | /view/yMin: `yMin` is not below `yMax`; the "
             "chart takes its range from its values"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "lo"}, "q1": {"row": "none"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMax": {"ref": "ten"})",
             "yRange=[0,10] series=[b;false;[@0,gap;;|@1,gap;;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "d"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}])",
             "series=[b;false;[];box] | /view/series/0/low: a chart value is a number or a quantity; this one is left "
             "out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "d"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yScale": "log")",
             "series=[b;false;[];box] | /view/series/0/low: a chart value is a number or a quantity; this one is left "
             "out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "d"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMin": {"ref": "ten"})",
             "yRange=[0,1] series=[b;false;[];box] | /view/series/0/low: a chart value is a number or a quantity; "
             "this one is left out| /view/yMin: `yMin` is not below `yMax`; the chart takes its range from its "
             "values"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "d"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMax": {"ref": "ten"})",
             "yRange=[0,10] series=[b;false;[];box] | /view/series/0/low: a chart value is a number or a quantity; "
             "this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "neg"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}])",
             "series=[b;false;[@0,10{-2/10/10/100};;|@1,100{-4/100/100/1000};;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "neg"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yScale": "log")",
             "series=[b;false;[];box] | /view/series/0/low: a logarithmic axis holds numbers above 0; this one is "
             "left out"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "neg"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMin": {"ref": "ten"})",
             "yRange=[10,1050.2] series=[b;false;[@0,10{10/10/10/100}↓;;|@1,100{10/100/100/1000}↓;;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "b", "style": "box", "low": {"row": "neg"}, "q1": {"row": "q1"}, "q3": {"row": "q3"}, "high": {"row": "hi"}}], "yMax": {"ref": "ten"})",
             "yRange=[-54.2,10] series=[b;false;[@0,10{-2/10/10/10}↑;;|@1,10{-4/10/10/10}↑;;];box] "},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "y"}}])",
             "series=[;false;[@1..10,10;;|@100..1000,100;;];histogram] "},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "y"}}], "xScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "y"}}], "yScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "to"}, "xTo": {"row": "x"}, "y": {"row": "y"}}])",
             "series=[;false;[];histogram] | /view/series/0/xTo: a histogram bin's `x` is below its `xTo`; this bin "
             "is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "to"}, "xTo": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "to"}, "xTo": {"row": "x"}, "y": {"row": "y"}}], "yScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "none"}, "y": {"row": "y"}}])",
             "series=[;false;[];histogram] "},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "none"}, "y": {"row": "y"}}], "xScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "none"}, "y": {"row": "y"}}], "yScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "d"}, "xTo": {"row": "to"}, "y": {"row": "y"}}])",
             "series=[;false;[];histogram] | /view/series/0/xTo: a histogram bin's `x` is below its `xTo`; this bin "
             "is left out| /view/series: a chart's `x` values are all numbers or all dates and instants; the points "
             "are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "d"}, "xTo": {"row": "to"}, "y": {"row": "y"}}], "xScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "d"}, "xTo": {"row": "to"}, "y": {"row": "y"}}], "yScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "neg"}}])",
             "series=[;false;[];histogram] | /view/series/0/xTo: a histogram bin's `y` is not below 0; this bin is "
             "left out"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "neg"}}], "xScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "neg"}}], "yScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "none"}}])",
             "series=[;false;[@1..10,gap;;|@100..1000,gap;;];histogram] "},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "none"}}], "xScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "style": "histogram", "x": {"row": "x"}, "xTo": {"row": "to"}, "y": {"row": "none"}}], "yScale": "log")",
             "refused | /view/series/0/style: a `histogram` series is drawn on linear axes"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "a", "style": "bars"}])",
             "series=[a;false;[@0,10;;|@1,100;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "label": "a", "style": "bars"}], "yMin": {"ref": "ten"})",
             "yRange=[10,105] series=[a;false;[@0,10;;|@1,100;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "a", "style": "bars"}])",
             "series=[a;false;[@1,10;;|@100,100;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "a", "style": "bars"}], "yMin": {"ref": "ten"})",
             "yRange=[10,105] series=[a;false;[@1,10;;|@100,100;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}, "label": "a", "style": "bars"}])",
             "series=[a;false;[@1.782864e+12,10;;|@1783555200000,100;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}, "label": "a", "style": "bars"}], "yMin": {"ref": "ten"})",
             "yRange=[10,105] series=[a;false;[@1.782864e+12,10;;|@1783555200000,100;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}, "label": "a", "style": "bars"}])",
             "series=[a;false;[@0,10;;|@1,100;;];bars] | /view/series: a chart's `x` values are all numbers or all "
             "dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}, "label": "a", "style": "bars"}], "yMin": {"ref": "ten"})",
             "yRange=[10,105] series=[a;false;[@0,10;;|@1,100;;];bars] | /view/series: a chart's `x` values are all "
             "numbers or all dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "none"}, "y": {"row": "y"}, "label": "a", "style": "bars"}])",
             "series=[a;false;[];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "none"}, "y": {"row": "y"}, "label": "a", "style": "bars"}], "yMin": {"ref": "ten"})",
             "yRange=[0,1] series=[a;false;[];bars] | /view/yMin: `yMin` is not below `yMax`; the chart takes its "
             "range from its values"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "a", "style": "bars"}, {"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "b", "style": "bars"}])",
             "series=[a;false;[@1,10;;|@100,100;;];bars,b;false;[@1,10;;|@100,100;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "a", "style": "bars"}, {"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "b", "style": "bars"}], "stacked": true)",
             "series=[a;false;[@1,0..10;;|@100,0..100;;];bars,b;false;[@1,10..20;;|@100,100..200;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "a", "style": "bars"}, {"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "neg"}, "label": "b", "style": "bars"}], "stacked": true)",
             "series=[a;false;[@1,0..10;;|@100,0..100;;];bars,b;false;[@1,0..-2;;|@100,0..-4;;];bars] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}, "label": "a", "style": "bars"}, {"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}, "label": "b", "style": "bars"}])",
             "series=[a;false;[@0,10;;|@1,100;;];bars,b;false;[@0,10;;|@1,100;;];bars] | /view/series: a chart's `x` "
             "values are all numbers or all dates and instants; the points are spaced by index"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "y"}}], "xScale": "log")",
             "series=[;true;[@0,10;;|@2,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "d"}, "y": {"row": "y"}}], "xScale": "log")",
             "series=[;true;[]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "m"}, "y": {"row": "y"}}], "xScale": "log")",
             "series=[;true;[@0,10;;]] | /view/series/0/x: a logarithmic axis holds numbers above 0; this one is left "
             "out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "w"}}])",
             "series=[;true;[@1,10;;|@100,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "w"}}], "yScale": "log")",
             "series=[;true;[@1,1;;|@100,2;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "d"}}])",
             "series=[;true;[]] | /view/series/0/y: a chart value is a number or a quantity; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "d"}}], "yScale": "log")",
             "series=[;true;[]] | /view/series/0/y: a chart value is a number or a quantity; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "none"}}])",
             "series=[;true;[@1,gap;;|@100,gap;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "none"}}], "yScale": "log")",
             "series=[;true;[@1,gap;;|@100,gap;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "neg"}}])",
             "series=[;true;[@1,-2;;|@100,-4;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "neg"}}], "yScale": "log")",
             "series=[;true;[]] | /view/series/0/y: a logarithmic axis holds numbers above 0; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "flag"}}])",
             "series=[;true;[]] | /view/series/0/y: a chart value is a number or a quantity; this one is left out"},
            {R"("series": [{"points": {"ref": "rows"}, "x": {"row": "x"}, "y": {"row": "flag"}}], "yScale": "log")",
             "series=[;true;[]] | /view/series/0/y: a chart value is a number or a quantity; this one is left out"},
            {R"("series": [{"points": {"ref": "none"}, "y": {"row": "y"}}])", "series=[;true;[]] "},
            {R"("series": [{"points": {"ref": "word"}, "y": {"row": "y"}}])",
             "series=[;true;[]] | /view/series/0/points: `points` is a list; the series draws as empty"},
            {R"("series": [{"points": {"ref": "ten"}, "y": {"row": "y"}}])",
             "series=[;true;[]] | /view/series/0/points: `points` is a list; the series draws as empty"},
            {R"("series": [{"points": {"lit": [1, "a", null]}, "y": {"row": "y"}}])",
             "series=[;true;[@0,gap;;|@1,gap;;|@2,gap;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "tone"}, "note": {"row": "d"}, "xLabel": {"row": "d"}}])",
             "series=[;true;[2026-07-01@0,10;warn;2026-07-01|2026-07-09@1,100;err;2026-07-09]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "tone"}, "note": {"row": "none"}, "xLabel": {"row": "none"}}])",
             "series=[;true;[@0,10;warn;|@1,100;err;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "tone"}, "note": {"row": "y"}, "xLabel": {"row": "y"}}])",
             "series=[;true;[10@0,10;warn;10|100@1,100;err;100]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "d"}, "note": {"row": "d"}, "xLabel": {"row": "d"}}])",
             "series=[;true;[2026-07-01@0,10;;2026-07-01|2026-07-09@1,100;;2026-07-09]] | /view/series/0/tone: a "
             "chart tone is neutral, info, ok, warn or err; this one marks nothing"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "d"}, "note": {"row": "none"}, "xLabel": {"row": "none"}}])",
             "series=[;true;[@0,10;;|@1,100;;]] | /view/series/0/tone: a chart tone is neutral, info, ok, warn or "
             "err; this one marks nothing"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "d"}, "note": {"row": "y"}, "xLabel": {"row": "y"}}])",
             "series=[;true;[10@0,10;;10|100@1,100;;100]] | /view/series/0/tone: a chart tone is neutral, info, ok, "
             "warn or err; this one marks nothing"},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "none"}, "note": {"row": "d"}, "xLabel": {"row": "d"}}])",
             "series=[;true;[2026-07-01@0,10;;2026-07-01|2026-07-09@1,100;;2026-07-09]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "none"}, "note": {"row": "none"}, "xLabel": {"row": "none"}}])",
             "series=[;true;[@0,10;;|@1,100;;]] "},
            {R"("series": [{"points": {"ref": "rows"}, "y": {"row": "y"}, "tone": {"row": "none"}, "note": {"row": "y"}, "xLabel": {"row": "y"}}])",
             "series=[;true;[10@0,10;;10|100@1,100;;100]] "},
        });
}
