// SPDX-License-Identifier: Apache-2.0

// Every key of every element that takes an expression, given values of every shape by the application: an element
// shows what it can, and shows what it did before once the value is right again.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstddef>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/value.hpp>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace {

namespace ui = morph::ui;
using morph::ui::testing::Harness;

// A key of an element that reads the application's value of the same name, with a value that is right for it. A name
// with a dot is not a key: `fixed` reads it where it needs it.
struct Bound {
    std::string_view name;
    std::string_view right;
};

struct Element {
    std::string_view kind;
    std::string_view fixed;  // the rest of its keys, as JSON members
    std::vector<Bound> bound;
};

std::vector<Element> const& elements() {
    static std::vector<Element> const all{
        {.kind = "text",
         .fixed = R"("align":"end")",
         .bound = {{.name = "text", .right = R"("a")"},
                   {.name = "role", .right = R"("muted")"},
                   {.name = "tooltip", .right = R"("tip")"},
                   {.name = "sizing", .right = R"("fill")"},
                   {.name = "surface", .right = R"("raised")"},
                   {.name = "errors", .right = R"(["bad"])"},
                   {.name = "tone", .right = R"("warn")"}}},
        {.kind = "text",
         .fixed = "",
         .bound = {{.name = "spans",
                    .right = R"([{"text":"a","tone":"err","strong":true},{"text":"b","mono":true}])"}}},
        {.kind = "button",
         .fixed = R"("onClick":[])",
         .bound = {{.name = "label", .right = R"("go")"}, {.name = "icon", .right = R"("plus")"}}},
        {.kind = "textInput",
         .fixed = R"("onChange":[],"onCommit":[])",
         .bound = {{.name = "value", .right = R"("abc")"},
                   {.name = "placeholder", .right = R"("type")"},
                   {.name = "mode", .right = R"("singleLine")"},
                   {.name = "icon", .right = R"("search")"},
                   {.name = "unit", .right = R"("mg")"},
                   {.name = "decimals", .right = "2"},
                   {.name = "prefix", .right = R"("~")"},
                   {.name = "label", .right = R"("Name")"},
                   {.name = "errors", .right = R"(["bad"])"},
                   {.name = "description", .right = R"("why")"},
                   {.name = "labelHint", .right = R"("hint")"},
                   {.name = "tone", .right = R"("err")"}}},
        {.kind = "checkbox",
         .fixed = R"("onChange":[])",
         .bound = {{.name = "label", .right = R"("on")"}, {.name = "checked", .right = "true"}}},
        {.kind = "select",
         .fixed = R"("onChange":[])",
         .bound = {{.name = "options", .right = R"([{"value":"a","label":"A"},"b",{"value":3,"label":"three"}])"},
                   {.name = "selected", .right = R"("a")"},
                   {.name = "style", .right = R"("dropdown")"},
                   {.name = "label", .right = R"("Pick")"}}},
        {.kind = "menu",
         .fixed = R"("style":"button","items":[{"label":{"host":"item.label"},"icon":{"host":"item.icon"},)"
                  R"("checked":{"host":"item.checked"},"description":{"host":"item.description"},"onClick":[]}])",
         .bound = {{.name = "label", .right = R"("More")"},
                   {.name = "icon", .right = R"("dots")"},
                   {.name = "item.label", .right = R"("One")"},
                   {.name = "item.icon", .right = R"("plus")"},
                   {.name = "item.checked", .right = "true"},
                   {.name = "item.description", .right = R"("first")"}}},
        {.kind = "column",
         .fixed = R"("children":[{"kind":"text","text":"a"}])",
         .bound = {{.name = "gap", .right = "1"}, {.name = "padding", .right = "1"}}},
        {.kind = "group",
         .fixed = R"("children":[{"kind":"text","text":"a"}])",
         .bound = {{.name = "label", .right = R"("G")"},
                   {.name = "description", .right = R"("d")"},
                   {.name = "errors", .right = R"(["bad"])"},
                   {.name = "gap", .right = "1"}}},
        {.kind = "grid",
         .fixed = R"("children":[{"kind":"text","text":"a","span":{"host":"child.span"}},{"kind":"text","text":"b"}])",
         .bound = {{.name = "gap", .right = "1"},
                   {.name = "columns", .right = "2"},
                   {.name = "child.span", .right = "1"}}},
        {.kind = "panel",
         .fixed = R"("children":[{"kind":"text","text":"a"}],"onToggle":[])",
         .bound = {{.name = "title", .right = R"("P")"},
                   {.name = "gap", .right = "1"},
                   {.name = "padding", .right = "1"},
                   {.name = "collapsible", .right = "true"},
                   {.name = "collapsed", .right = "false"}}},
        {.kind = "scroll",
         .fixed = R"("children":[{"kind":"text","text":"a"}])",
         .bound = {{.name = "axis", .right = R"("vertical")"}}},
        {.kind = "switch",
         .fixed = R"("cases":[{"when":"a","children":[{"kind":"text","text":"A"}]},)"
                  R"({"when":{"host":"case.when"},"children":[{"kind":"text","text":"B"}]}],)"
                  R"("default":[{"kind":"text","text":"none"}])",
         .bound = {{.name = "on", .right = R"("a")"}, {.name = "case.when", .right = "1"}}},
        {.kind = "tabs",
         .fixed = R"("tabs":[{"id":"one","label":{"host":"tab.label"},"children":[{"kind":"text","text":"a"}]},)"
                  R"({"id":"two","label":"Two","children":[{"kind":"text","text":"b"}]}],"onChoose":[])",
         .bound = {{.name = "selected", .right = R"("one")"},
                   {.name = "moreLabel", .right = R"("more")"},
                   {.name = "tab.label", .right = R"("One")"}}},
        {.kind = "dialog",
         .fixed = R"("open":true,"children":[{"kind":"text","text":"a"}],"onDismiss":[],"closeButton":true)",
         .bound = {{.name = "title", .right = R"("D")"},
                   {.name = "description", .right = R"("d")"},
                   {.name = "gap", .right = "1"},
                   {.name = "dismissLabel", .right = R"("Close")"},
                   {.name = "headNote", .right = R"("n")"},
                   {.name = "footerNote", .right = R"("f")"}}},
        {.kind = "drawer",
         .fixed = R"("open":true,"children":[{"kind":"text","text":"a"}],"onDismiss":[])",
         .bound = {{.name = "title", .right = R"("D")"},
                   {.name = "side", .right = R"("end")"},
                   {.name = "descriptionSpans", .right = R"([{"text":"a"}])"}}},
        {.kind = "busy", .fixed = R"("active":true)", .bound = {{.name = "label", .right = R"("wait")"}}},
        {.kind = "forEach",
         .fixed = R"("key":{"row":"id"},"children":[{"kind":"text","text":{"row":"name"}}])",
         .bound = {{.name = "rows", .right = R"([{"id":1,"name":"a"},{"id":2,"name":"b"}])"},
                   {.name = "axis", .right = R"("vertical")"},
                   {.name = "gap", .right = "1"}}},
        {.kind = "tree",
         .fixed = R"("key":{"row":"id"},"nested":{"row":"kids"},"children":[{"kind":"text","text":{"row":"id"}}],)"
                  R"("onToggle":[],"onSelect":[])",
         .bound = {{.name = "rows", .right = R"([{"id":1,"kids":[{"id":2,"kids":[]}]},{"id":3,"kids":null}])"},
                   {.name = "expanded", .right = "[1]"},
                   {.name = "selected", .right = "2"},
                   {.name = "label", .right = R"("T")"}}},
        {.kind = "table",
         .fixed = R"("testId":"list","key":{"row":"id"},"onSelectionChange":[],"onSortChange":[],)"
                  R"("onLayoutChange":[],"onFiltersChange":[],"rowLabel":{"row":"name"},)"
                  R"("rowTone":{"host":"row.tone"},"rowSpans":{"host":"row.spans"},"columns":[)"
                  R"({"id":"id","label":{"host":"column.label"},"width":{"host":"column.width"},"sortable":true},)"
                  R"({"id":"name","label":"Name","filterable":true,"role":{"host":"column.role"},)"
                  R"("tone":{"host":"column.tone"},"tooltip":{"host":"column.tooltip"}}])",
         .bound = {{.name = "rows", .right = R"([{"id":1,"name":"a"},{"id":2,"name":"b"},{"id":3,"name":null}])"},
                   {.name = "selectionMode", .right = R"("multiple")"},
                   {.name = "selection", .right = "[2]"},
                   {.name = "sort", .right = R"([{"column":"id","direction":"desc"}])"},
                   {.name = "layout", .right = R"([{"id":"name"},{"id":"id"}])"},
                   {.name = "row.tone", .right = R"("warn")"},
                   {.name = "row.spans", .right = "null"},
                   {.name = "column.label", .right = R"("Id")"},
                   {.name = "column.width", .right = "12"},
                   {.name = "column.role", .right = R"("muted")"},
                   {.name = "column.tone", .right = R"("err")"},
                   {.name = "column.tooltip", .right = R"("tip")"}}},
        {.kind = "table",
         .fixed = R"("testId":"list","key":{"row":"id"})",
         .bound = {{.name = "rows", .right = R"([{"id":1,"name":"a"},{"id":2,"name":"b"},{"id":3,"name":null}])"},
                   {.name = "columns", .right = R"([{"id":"id","label":"Id"},{"id":"name","label":"Name"}])"},
                   {.name = "pageSize", .right = "2"},
                   {.name = "page", .right = "1"}}},
        {.kind = "dateTimeInput",
         .fixed = R"("onChange":[])",
         .bound = {{.name = "mode", .right = R"("date")"}, {.name = "label", .right = R"("When")"}}},
        {.kind = "slider",
         .fixed = R"("onChange":[],"onCommit":[])",
         .bound = {{.name = "value", .right = "5"},
                   {.name = "min", .right = "0"},
                   {.name = "max", .right = "10"},
                   {.name = "step", .right = "1"},
                   {.name = "label", .right = R"("S")"}}},
        {.kind = "colorInput",
         .fixed = R"("onChange":[])",
         .bound = {{.name = "value", .right = R"("#102030")"},
                   {.name = "swatches", .right = R"(["#ffffff",{"value":"#000000","label":"black"}])"},
                   {.name = "label", .right = R"("C")"}}},
        {.kind = "banner",
         .fixed = R"("onDismiss":[],"action":{"label":{"host":"action.label"},"onClick":[]})",
         .bound = {{.name = "tone", .right = R"("warn")"},
                   {.name = "text", .right = R"("b")"},
                   {.name = "dismissible", .right = "true"},
                   {.name = "action.label", .right = R"("Fix")"}}},
        {.kind = "badge",
         .fixed = R"("onRemove":[])",
         .bound = {{.name = "tone", .right = R"("ok")"},
                   {.name = "text", .right = R"("b")"},
                   {.name = "icon", .right = R"("dot")"},
                   {.name = "removeLabel", .right = R"("remove")"}}},
        {.kind = "progress",
         .fixed = "",
         .bound = {{.name = "value", .right = R"({"num":1,"den":2})"}, {.name = "label", .right = R"("half")"}}},
        {.kind = "steps",
         .fixed = "",
         .bound = {{.name = "items", .right = R"([{"label":"a","state":"done"},{"label":"b","state":"active"}])"},
                   {.name = "current", .right = "1"}}},
        {.kind = "keyValue",
         .fixed = "",
         .bound = {{.name = "items",
                    .right = R"([{"label":"a","value":"b"},{"label":"c","value":1,"spans":[{"text":"x"}]}])"}}},
        {.kind = "emptyState",
         .fixed = "",
         .bound = {{.name = "title", .right = R"("none")"},
                   {.name = "text", .right = R"("t")"},
                   {.name = "icon", .right = R"("box")"}}},
        {.kind = "chart",
         .fixed = R"("lines":[{"value":{"host":"line.value"},"label":{"host":"line.label"},)"
                  R"("tone":{"host":"line.tone"}}],"bands":[{"from":{"host":"band.from"},"to":{"host":"band.to"},)"
                  R"("label":{"host":"band.label"},"tone":{"host":"band.tone"}}],)"
                  R"("yTicks":[{"value":{"host":"tick.value"},"label":{"host":"tick.label"}}],)"
                  R"("series":[{"points":{"host":"series.points"},"y":{"row":"y"},"xLabel":{"row":"at"},)"
                  R"("tone":{"row":"tone"},"note":{"row":"note"},"label":{"host":"series.label"}}])",
         .bound = {{.name = "summary", .right = R"("trend")"},
                   {.name = "series.points", .right = R"([{"y":1,"at":"a"},{"y":3}])"},
                   {.name = "line.value", .right = "4"},
                   {.name = "line.label", .right = R"("limit")"},
                   {.name = "line.tone", .right = R"("warn")"},
                   {.name = "band.from", .right = "1"},
                   {.name = "band.to", .right = "2"},
                   {.name = "band.label", .right = R"("band")"},
                   {.name = "band.tone", .right = R"("ok")"},
                   {.name = "tick.value", .right = "1"},
                   {.name = "tick.label", .right = R"("one")"},
                   {.name = "series.label", .right = R"("s")"},
                   {.name = "yMin", .right = "0"},
                   {.name = "yMax", .right = "10"},
                   {.name = "yLabel", .right = R"("mg")"}}},
        {.kind = "chart",
         .fixed = R"("summary":"box","series":[{"points":{"host":"series.points"},"style":"box","x":{"row":"x"},)"
                  R"("y":{"row":"y"},"low":{"row":"low"},"q1":{"row":"q1"},"q3":{"row":"q3"},"high":{"row":"high"}}])",
         .bound = {{.name = "series.points",
                    .right =
                        R"([{"x":1,"y":5,"low":1,"q1":3,"q3":6,"high":9},{"x":2,"y":5,"low":4,"q1":4,"q3":6}])"}}},
        {.kind = "chart",
         .fixed = R"("summary":"line","series":[{"points":{"host":"series.points"},"y":{"row":"y"},)"
                  R"("tone":{"row":"tone"},"note":{"row":"note"},"xLabel":{"row":"at"}}])",
         .bound = {{.name = "series.points",
                    .right =
                        R"([{"y":1,"at":"a","tone":"err","note":"n"},{"y":null},{"y":{"num":5,"den":2,"dp":1}}])"}}},
        {.kind = "splitter",
         .fixed = R"("children":[{"kind":"text","text":"a"},{"kind":"text","text":"b"}])",
         .bound = {{.name = "orientation", .right = R"("vertical")"}, {.name = "sizes", .right = "[1,2]"}}},
        {.kind = "collapsible",
         .fixed = R"("open":true,"children":[{"kind":"text","text":"a"}])",
         .bound = {{.name = "title", .right = R"("C")"}, {.name = "gap", .right = "1"}}},
        {.kind = "dropZone",
         .fixed = R"("children":[{"kind":"text","text":"a"}],"onDrop":[])",
         .bound = {{.name = "accept", .right = R"(["csv"])"}, {.name = "multiple", .right = "true"}}},
        {.kind = "localeScope",
         .fixed = R"("children":[{"kind":"text","text":"a"}])",
         .bound = {{.name = "locale", .right = R"("de")"}}},
    };
    return all;
}

ui::Value valueOf(std::string_view json) {
    auto const parsed = ui::parseJson(json);
    REQUIRE(parsed.has_value());
    auto value = ui::valueFromJson(*parsed);
    REQUIRE(value.has_value());
    return std::move(*value);
}

std::string documentOf(Element const& element) {
    std::string node = R"({"kind":")" + std::string{element.kind} + '"';
    if (!element.fixed.empty()) {
        node += "," + std::string{element.fixed};
    }
    for (Bound const& bound : element.bound) {
        if (!bound.name.contains('.')) {
            node += ",\"" + std::string{bound.name} + R"(":{"host":")" + std::string{bound.name} + "\"}";
        }
    }
    return R"({"vocab":"ui/1","id":"s","view":{"kind":"column","children":[)" + node + "}]}}";
}

// The screen without the numbers of its widgets, which a part built again has new ones of.
std::string shown(Harness const& h) {
    static std::regex const numbers{"#[0-9]+"};
    return std::regex_replace(h.backend.dump(), numbers, "#");
}

}  // namespace

// Mutation: read a splitter's sizes as a list whenever they are not `null`.
TEST_CASE("wrong values: an element given a value of another shape shows what it can, and recovers with the right one",
          "[ui][interpreter][wrong-values]") {
    std::size_t const at = GENERATE(Catch::Generators::range(std::size_t{0}, elements().size()));
    Element const& element = elements().at(at);
    CAPTURE(element.kind, documentOf(element));
    Harness h;
    morph::testing::OwnerProbeRecorder const probe{h.owner.coreExecutor()};
    ui::ValueRecord right;
    for (Bound const& bound : element.bound) {
        right.insert_or_assign(std::string{bound.name}, valueOf(bound.right));
    }
    h.session.setHostValues(right);
    auto const screen = h.mount(documentOf(element));
    std::string const before = shown(h);
    for (Bound const& bound : element.bound) {
        CAPTURE(bound.name);
        for (std::string_view const wrong :
             {"null", "true", "0", "-1", "3", "1000000000000", R"("")", R"("x")", R"({"num":5,"den":2,"dp":1})", "[]",
              R"(["a",1,null,"a",[2]])", R"({"a":1})", R"([{"text":1},{"id":1,"label":2,"value":[]},{"id":1}])",
              R"([{"id":"id","width":-4,"column":"none","direction":"up","state":"odd","tone":"odd"}])",
              R"({"columns":{"none":[{"op":"odd"}]},"groups":3})"}) {
            CAPTURE(wrong);
            ui::ValueRecord values = right;
            values.insert_or_assign(std::string{bound.name}, valueOf(wrong));
            h.session.setHostValues(std::move(values));
            h.settle();
            REQUIRE(probe.count(morph::reactive::detail::site::kEffectThrew) == 0);
            h.session.setHostValues(right);
            h.settle();
            REQUIRE(shown(h) == before);
        }
    }
}
