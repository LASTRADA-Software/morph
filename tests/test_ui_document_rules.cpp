// SPDX-License-Identifier: Apache-2.0

// The loader's rules for a chart, a table, a head and a text's spans: each document breaks one rule and is refused at
// the key that breaks it, and each near miss beside it loads.

#include <catch2/catch_test_macros.hpp>
#include <morph/ui/document.hpp>
#include <string>
#include <string_view>

using morph::ui::loadDocumentText;

namespace {

// A document of @p view, with @p top keys before it.
std::string document(std::string_view view, std::string_view top = "") {
    return std::string{R"({"vocab": "ui/1", "id": "r", )"} + std::string{top} + R"( "view": )" + std::string{view} +
           "}";
}

// Why @p text is refused, as `path: reason`; `loads` when it is not.
std::string refusal(std::string const& text) {
    auto const loaded = loadDocumentText(text);
    return loaded ? std::string{"loads"} : loaded.error().path + ": " + loaded.error().reason;
}

// A chart of one series, with @p extra keys on the chart and on its series.
std::string chart(std::string_view extra, std::string_view seriesExtra = "", std::string_view lines = "[]") {
    return document(std::string{R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []},
        "y": {"row": "v"})"} +
                    std::string{seriesExtra} + "}], \"lines\": " + std::string{lines} + std::string{extra} + "}");
}

// A table over rows with one sortable column `a` and one plain column `b`, with @p extra keys.
std::string rowsTable(std::string_view extra, std::string_view top = "") {
    return document(std::string{R"({"kind": "table", "rows": {"lit": []}, "columns": [
        {"id": "a", "label": "A", "sortable": true}, {"id": "b", "label": "B"}])"} +
                        std::string{extra} + "}",
                    top);
}

constexpr std::string_view kModels = R"("models": {"sample": {"type": "Lims_SampleModel"}},)";

// A model-backed table with @p extra keys.
std::string modelTable(std::string_view extra) {
    return document(
        std::string{R"({"kind": "table", "model": "sample", "action": "Lims_ListResults")"} + std::string{extra} + "}",
        kModels);
}

}  // namespace

// Mutation: drop the line count check (seventeen lines load).
TEST_CASE("ui document rules: a chart's lines, places and literal ends", "[ui][document][chart]") {
    std::string lines = "[";
    for (int index = 0; index < 17; ++index) {
        lines += std::string{index == 0 ? "" : ","} + R"({"value": 1})";
    }
    lines += ']';
    CHECK(refusal(chart("", "", lines)) == "/view/lines: a chart draws at most 16 reference lines");
    CHECK(refusal(chart(R"(, "yPlaces": 18)")) == "loads");
    CHECK(refusal(chart(R"(, "yPlaces": 19)")) == "/view/yPlaces: `yPlaces` is a literal integer from 0 to 18");
    CHECK(refusal(chart(R"(, "yPlaces": -1)")) == "/view/yPlaces: `yPlaces` is a literal integer from 0 to 18");
    CHECK(refusal(chart(R"(, "yPlaces": "two")")) == "/view/yPlaces: `yPlaces` is a literal integer from 0 to 18");
    CHECK(refusal(document(R"({"kind": "chart", "summary": "s", "yPlaces": {"ref": "n"},
        "series": [{"points": {"lit": []}, "y": {"row": "v"}}]})",
                           R"("state": {"n": {"init": 1}},)")) ==
          "/view/yPlaces: `yPlaces` is a literal integer from 0 to 18");
    CHECK(refusal(chart(R"(, "yMin": 10, "yMax": 5)")) == "/view/yMin: `yMin` is above `yMax`");
    CHECK(refusal(chart(R"(, "yMin": 5, "yMax": 10)")) == "loads");
    // Ends that are not both literal numbers are checked when they are evaluated.
    CHECK(refusal(chart(R"(, "yMin": "ten", "yMax": 5)")) == "loads");
    CHECK(refusal(chart(R"(, "yMin": 10)")) == "loads");
}

// Mutation: let a literal tone name anything (`loud` loads).
TEST_CASE("ui document rules: a literal tone on a chart's series or line names one of the five",
          "[ui][document][chart]") {
    CHECK(refusal(chart("", R"(, "tone": "loud")")) ==
          "/view/series/0/tone: `tone` is `neutral`, `info`, `ok`, `warn` or `err`");
    CHECK(refusal(chart("", R"(, "tone": 3)")) ==
          "/view/series/0/tone: `tone` is `neutral`, `info`, `ok`, `warn` or `err`");
    CHECK(refusal(chart("", R"(, "tone": null)")) == "loads");
    CHECK(refusal(chart("", R"(, "tone": "warn")")) == "loads");
    CHECK(refusal(chart("", "", R"([{"value": 1, "tone": "loud"}])")) ==
          "/view/lines/0/tone: `tone` is `neutral`, `info`, `ok`, `warn` or `err`");
}

namespace {

// @p count parts made by @p part, as a JSON list; @p part takes the part's index.
template <typename Part>
std::string partsOf(int count, Part part) {
    std::string list = "[";
    for (int index = 0; index < count; ++index) {
        list += (index == 0 ? "" : ",") + part(index);
    }
    return list + "]";
}

std::string tickAt(int index) { return R"({"value": )" + std::to_string(index + 1) + "}"; }

}  // namespace

// Mutation: read an unknown scale as linear (`logarithmic` loads).
TEST_CASE("ui document rules: a chart's scale is linear or log, and nothing else", "[ui][document][chart]") {
    CHECK(refusal(chart(R"(, "yScale": "log")")) == "loads");
    CHECK(refusal(chart(R"(, "yScale": "linear")")) == "loads");
    CHECK(refusal(chart(R"(, "yScale": "logarithmic")")) == "/view/yScale: `yScale` is `linear` or `log`");
    CHECK(refusal(chart(R"(, "xScale": "Log")", R"(, "x": {"row": "s"})")) ==
          "/view/xScale: `xScale` is `linear` or `log`");
    CHECK(refusal(chart(R"(, "xScale": "log")", R"(, "x": {"row": "s"})")) == "loads");
    CHECK(refusal(chart(R"(, "xScale": "log")")) ==
          "/view/xScale: a logarithmic horizontal axis places points by `x`");
}

// Mutation: drop the bars check on a log axis (a bars series on `yScale: log` loads).
TEST_CASE("ui document rules: a log axis refuses bars and literal values at or below 0", "[ui][document][chart]") {
    CHECK(refusal(chart(R"(, "yScale": "log")", R"(, "style": "bars")")) ==
          "/view/series/0/style: a `bars` series grows from 0, which a logarithmic axis does not hold");
    CHECK(refusal(chart(R"(, "xScale": "log")", R"(, "x": {"row": "s"}, "style": "bars")")) ==
          "/view/series/0/style: a `bars` series grows from 0, which a logarithmic axis does not hold");
    CHECK(refusal(chart(R"(, "yScale": "log", "yMin": 0)")) == "/view/yMin: a logarithmic axis holds values above 0");
    CHECK(refusal(chart(R"(, "yScale": "log", "yMax": -1)")) == "/view/yMax: a logarithmic axis holds values above 0");
    CHECK(refusal(chart(R"(, "yScale": "log", "yMin": {"lit": {"num": 1, "den": 100, "dp": 2}})")) == "loads");
    CHECK(refusal(chart(R"(, "yScale": "log")", "", R"([{"value": 0}])")) ==
          "/view/lines/0/value: a logarithmic axis holds values above 0");
    CHECK(refusal(chart(R"(, "yScale": "log", "bands": [{"from": -1, "to": 2}])")) ==
          "/view/bands/0/from: a logarithmic axis holds values above 0");
    CHECK(refusal(chart(R"(, "yScale": "log", "yTicks": [{"value": 0}])")) ==
          "/view/yTicks/0/value: a logarithmic axis holds values above 0");
    CHECK(refusal(chart(R"(, "xScale": "log", "xTicks": [{"value": 0}])", R"(, "x": {"row": "s"})")) ==
          "/view/xTicks/0/value: a logarithmic axis holds values above 0");
    CHECK(refusal(chart(R"(, "xScale": "log", "xLines": [{"value": -2}])", R"(, "x": {"row": "s"})")) ==
          "/view/xLines/0/value: a logarithmic axis holds values above 0");
    CHECK(refusal(chart(R"(, "xScale": "log")", R"(, "x": 0)")) ==
          "/view/series/0/x: a logarithmic axis holds values above 0");
    // The same values on a linear axis load.
    CHECK(refusal(chart(R"(, "yMin": 0, "yTicks": [{"value": 0}], "bands": [{"from": -1, "to": 2}])")) == "loads");
}

// Mutation: compare the tick count with `>=` (exactly 24 ticks are refused).
TEST_CASE("ui document rules: a chart's ticks, bands and x lines, at their limits and one past",
          "[ui][document][chart]") {
    CHECK(refusal(chart(", \"yTicks\": " + partsOf(24, tickAt))) == "loads");
    CHECK(refusal(chart(", \"yTicks\": " + partsOf(25, tickAt))) == "/view/yTicks: `yTicks` lists at most 24 ticks");
    CHECK(refusal(chart(", \"xTicks\": " + partsOf(25, tickAt))) == "/view/xTicks: `xTicks` lists at most 24 ticks");
    auto const band = [](int index) {
        return R"({"from": )" + std::to_string(index) + R"(, "to": )" + std::to_string(index + 1) + "}";
    };
    CHECK(refusal(chart(", \"bands\": " + partsOf(8, band))) == "loads");
    CHECK(refusal(chart(", \"bands\": " + partsOf(9, band))) == "/view/bands: a chart draws at most 8 bands");
    CHECK(refusal(chart(", \"xLines\": " + partsOf(16, tickAt))) == "loads");
    CHECK(refusal(chart(", \"xLines\": " + partsOf(17, tickAt))) == "/view/xLines: a chart draws at most 16 x lines");
    // 32 code points load, 33 do not; `µ` is two bytes and one code point.
    std::string label32;
    for (int index = 0; index < 32; ++index) {
        label32 += "\xC2\xB5";
    }
    CHECK(refusal(chart(R"(, "yTicks": [{"value": 1, "label": ")" + label32 + R"("}])")) == "loads");
    CHECK(refusal(chart(R"(, "yTicks": [{"value": 1, "label": ")" + label32 + R"(m"}])")) ==
          "/view/yTicks/0/label: a tick's label is at most 32 characters");
}

// Mutation: drop the duplicate check (two ticks at 1 load).
TEST_CASE("ui document rules: a chart's literal ticks list each value once, and a band runs upward",
          "[ui][document][chart]") {
    CHECK(refusal(chart(
              R"(, "yTicks": [{"value": 1}, {"value": 2}, {"value": {"lit": {"num": 10, "den": 10, "dp": 1}}}])")) ==
          "/view/yTicks/2/value: `yTicks` lists each value once");
    CHECK(refusal(chart(R"(, "xTicks": [{"value": 2}, {"value": 1}])")) == "loads");
    CHECK(refusal(chart(R"(, "bands": [{"from": 2, "to": 2}])")) ==
          "/view/bands/0/from: a band's `from` is below its `to`");
    CHECK(refusal(chart(R"(, "bands": [{"from": 3, "to": 2}])")) ==
          "/view/bands/0/from: a band's `from` is below its `to`");
    CHECK(refusal(chart(R"(, "bands": [{"from": 1, "to": 2, "tone": "loud"}])")) ==
          "/view/bands/0/tone: `tone` is `neutral`, `info`, `ok`, `warn` or `err`");
    CHECK(refusal(chart(R"(, "xLines": [{"value": 1, "style": "wavy"}])")) ==
          "/view/xLines/0/style: `style` is `solid`, `dashed` or `dotted`");
    CHECK(refusal(chart(R"(, "bands": [{"from": 1}])")) != "loads");
}

// Mutation: skip checkLiteralSort (each malformed sort loads).
TEST_CASE("ui document rules: a literal sort names sortable columns, each once, with a direction",
          "[ui][document][table]") {
    CHECK(refusal(rowsTable(R"(, "sort": {"lit": [{"column": "a", "direction": "desc"}]})")) == "loads");
    CHECK(refusal(rowsTable(R"(, "sort": null)")) == "loads");
    CHECK(refusal(rowsTable(R"(, "sort": {"lit": "a"})")).starts_with("/view/sort: a table's sort is a list of keys"));
    CHECK(refusal(rowsTable(R"(, "sort": {"lit": [{"column": "a", "direction": "up"}]})"))
              .starts_with("/view/sort: a sort key is"));
    CHECK(refusal(rowsTable(R"(, "sort": {"lit": [{"column": "a"}]})")).starts_with("/view/sort: a sort key is"));
    CHECK(refusal(rowsTable(R"(, "sort": {"lit": [{"column": 1, "direction": "asc"}]})"))
              .starts_with("/view/sort: a sort key is"));
    CHECK(refusal(rowsTable(R"(, "sort": {"lit": [{"column": "b", "direction": "asc"}]})")) ==
          "/view/sort: the sort names `b`, which is not a sortable column");
    CHECK(refusal(rowsTable(
              R"(, "sort": {"lit": [{"column": "a", "direction": "asc"}, {"column": "a", "direction": "desc"}]})")) ==
          "/view/sort: the sort names `a` twice");
}

// Mutation: read `wrap` as an expression (the computed one loads).
TEST_CASE("ui document rules: a table column's wrap is a literal boolean", "[ui][document][table]") {
    auto const column = [](std::string_view wrap) {
        return document(R"({"kind": "table", "rows": {"lit": []}, "columns": [{"id": "a", "label": "A", "wrap": )" +
                        std::string{wrap} + "}]}");
    };
    CHECK(refusal(column("false")) == "loads");
    CHECK(refusal(column("true")) == "loads");
    CHECK_FALSE(refusal(column(R"({"ref": "x"})")) == "loads");
    CHECK_FALSE(refusal(column(R"("no")")) == "loads");
}

// Mutation: drop the model-backed checks (each of these tables loads).
TEST_CASE("ui document rules: a model-backed table's engine sorts, groups, pages and selects",
          "[ui][document][table]") {
    CHECK(refusal(modelTable("")) == "loads");
    CHECK(refusal(document(R"({"kind": "table", "model": "sample", "action": "Lims_ListResults",
        "columns": [{"id": "a", "label": "A", "sortable": true}]})",
                           kModels))
              .starts_with("/view/columns/0/sortable: a model-backed table's engine sorts"));
    CHECK(refusal(modelTable(R"(, "group": {"by": {"row": "a"}, "heading": {"kind": "text", "text": "g"}})"))
              .starts_with("/view/group: a model-backed table's engine shapes its rows"));
    CHECK(
        refusal(modelTable(R"(, "pageSize": 10)")).starts_with("/view/pageSize: a model-backed table's engine pages"));
    CHECK(refusal(modelTable(R"(, "page": 1)")).starts_with("/view/page: a model-backed table's engine pages"));
    CHECK(refusal(modelTable(R"(, "selectionMode": "multiple", "selection": {"lit": []})"))
              .starts_with("/view/selection: a model-backed table's engine owns its selection"));
}

// Mutation: accept any maxSortKeys (33 loads).
TEST_CASE("ui document rules: table: maxSortKeys is a rows table's literal from 1 to 32", "[ui][document][table]") {
    CHECK(refusal(rowsTable(R"(, "maxSortKeys": 1)")) == "loads");
    CHECK(refusal(rowsTable(R"(, "maxSortKeys": 32)")) == "loads");
    CHECK(refusal(rowsTable(R"(, "maxSortKeys": 33)")) == "/view/maxSortKeys: `maxSortKeys` is 1 to 32");
    CHECK(refusal(rowsTable(R"(, "maxSortKeys": 0)")) == "/view/maxSortKeys: `maxSortKeys` is 1 to 32");
    CHECK(refusal(rowsTable(R"(, "maxSortKeys": {"ref": "n"})", R"("state": {"n": {"init": 12}},)")) ==
          "/view/maxSortKeys: `maxSortKeys` is 1 to 32");
    CHECK(
        refusal(modelTable(R"(, "maxSortKeys": 12)")) ==
        "/view/maxSortKeys: `maxSortKeys` is a `rows` table's; a model's table carries its bound in its description");
}

// Mutation: the loader accepting any `configurable` literal.
TEST_CASE("ui document rules: table: configurable, locked and filterable are literals the loader checks",
          "[ui][document][table]") {
    std::string const shape =
        R"(/view/configurable: `configurable` is a literal `true`, `false`, or a list of "reorder", "hide", "pin" and "resize")";
    CHECK(refusal(rowsTable(R"(, "configurable": {"lit": ["reorder", "sort"]})")) ==
          "/view/configurable: `configurable` names `sort`; it lists reorder, hide, pin and resize");
    CHECK(refusal(rowsTable(R"(, "configurable": {"ref": "x"})", R"("state": {"x": {"init": true}},)")) == shape);
    CHECK(refusal(rowsTable(R"(, "configurable": "hide")")) == shape);
    CHECK(refusal(rowsTable(R"(, "configurable": {"lit": [1]})")) == shape);
    CHECK(refusal(rowsTable(R"(, "configurable": false)")) == "loads");
    CHECK(refusal(rowsTable(R"(, "configurable": {"lit": ["reorder", "hide", "pin", "resize"]})")) == "loads");
    CHECK(refusal(modelTable(R"(, "configurable": {"lit": ["hide"]})")) == "loads");
    auto const columns = [](std::string_view column) {
        return document(std::string{R"({"kind": "table", "rows": {"lit": []}, "columns": [)"} + std::string{column} +
                            R"(], "onLayoutChange": [{"set": "x", "value": {"ref": "event"}}],
                               "onFiltersChange": [{"set": "x", "value": {"ref": "event"}}]})",
                        R"("state": {"x": {"init": true}},)");
    };
    CHECK(refusal(columns(R"({"id": "a", "filterable": {"ref": "x"}})")) ==
          "/view/columns/0/filterable: `filterable` is a literal `true` or `false`");
    CHECK(refusal(columns(R"({"id": "a", "locked": {"ref": "x"}})")) ==
          "/view/columns/0/locked: `locked` is a literal `true` or `false`");
    CHECK(refusal(columns(R"({"id": "a", "locked": true, "filterable": false})")) == "loads");
}

// Mutation: accept any literal pageSize (0 loads).
TEST_CASE("ui document rules: a table's page holds a positive whole number of rows", "[ui][document][table]") {
    CHECK(refusal(rowsTable(R"(, "pageSize": 10, "page": 0)")) == "loads");
    CHECK(refusal(rowsTable(R"(, "pageSize": null)")) == "loads");
    CHECK(refusal(rowsTable(R"(, "pageSize": 0)")) == "/view/pageSize: a page holds a positive whole number of rows");
    CHECK(refusal(rowsTable(R"(, "pageSize": "ten")")) ==
          "/view/pageSize: a page holds a positive whole number of rows");
    CHECK(refusal(rowsTable(R"(, "page": 1)")).starts_with("/view/page: `page` picks a page of `pageSize` rows"));
}

// Mutation: accept a select column on any selection mode (`single` loads).
TEST_CASE("ui document rules: a select column and a bound selection need the modes that draw them",
          "[ui][document][table]") {
    CHECK(refusal(rowsTable(R"(, "selectColumn": true, "selectionMode": "multiple")")) == "loads");
    CHECK(refusal(rowsTable(R"(, "selectColumn": true, "selectionMode": "single")"))
              .starts_with("/view/selectColumn: a select column draws a table's selection of several rows"));
    CHECK(refusal(rowsTable(R"(, "selectColumn": true)")).starts_with("/view/selectColumn: a select column draws"));
    CHECK(refusal(rowsTable(R"(, "selectionMode": "none", "selection": {"lit": []})"))
              .starts_with("/view/selection: a table with `selection` selects rows"));
    CHECK(
        refusal(rowsTable(R"(, "selection": {"lit": []})")).starts_with("/view/selection: a table with `selection`"));
    CHECK(refusal(rowsTable(R"(, "selectionMode": {"ref": "mode"}, "selection": {"lit": []})",
                            R"("state": {"mode": {"init": "single"}},)")) == "loads");
}

// Mutation: drop the literal `selected` check (a tab id no tab has loads).
TEST_CASE("ui document rules: a literal selected tab names a tab", "[ui][document]") {
    constexpr std::string_view kTabs = R"({"kind": "tabs", "selected": %, "tabs": [
        {"id": "one", "label": "One", "children": [{"kind": "spacer"}]},
        {"id": "two", "label": "Two", "children": [{"kind": "spacer"}]}]})";
    auto const tabs = [kTabs](std::string_view selected) {
        std::string view{kTabs};
        view.replace(view.find('%'), 1, selected);
        return document(view);
    };
    CHECK(refusal(tabs(R"("two")")) == "loads");
    CHECK(refusal(tabs("null")) == "loads");
    CHECK(refusal(tabs(R"("three")")) == "/view/selected: `selected` names no tab of this node");
    CHECK(refusal(tabs("2")) == "/view/selected: `selected` names no tab of this node");
}

// Mutation: let a search take a select's keys (`options` on a search loads).
TEST_CASE("ui document rules: a head tool takes its own kind's keys and a positive width", "[ui][document]") {
    auto const tool = [](std::string_view keys) {
        return document(R"({"kind": "spacer"})",
                        std::string{R"("tools": [{"id": "t", "label": "T", )"} + std::string{keys} + "}],");
    };
    CHECK(refusal(tool(R"("kind": "search", "width": 12)")) == "loads");
    CHECK(refusal(tool(R"("kind": "search", "options": {"lit": ["a"]})")) ==
          "/tools/0/options: `options` is a select tool's");
    CHECK(refusal(tool(R"("kind": "select", "options": {"lit": ["a"]}, "placeholder": "p")")) ==
          "/tools/0/placeholder: `placeholder` is a search tool's");
    CHECK(refusal(tool(R"("kind": "search", "width": 0)")) ==
          "/tools/0/width: `width` is a literal whole number of units, 1 or more");
    CHECK(refusal(tool(R"("kind": "search", "width": "wide")")) ==
          "/tools/0/width: `width` is a literal whole number of units, 1 or more");
}

// Mutation: let a submenu take an id (it loads).
TEST_CASE("ui document rules: a head menu's submenu and separator take no id", "[ui][document]") {
    CHECK(refusal(document(R"({"kind": "spacer"})", R"("menu": [{"id": "export", "label": "Export",
        "items": [{"id": "csv", "label": "CSV"}]}],)")) ==
          "/menu/0/id: a submenu is opened, not chosen, and takes no `id`");
    CHECK(refusal(document(R"({"kind": "spacer"})", R"("menu": [{"id": "line", "separator": true}],)")) ==
          "/menu/0/id: a separator is a line between entries and takes no other key");
}

// Mutation: skip the literal spans check (a number for spans loads).
TEST_CASE("ui document rules: literal spans are a list of runs, each a string or a record of text and flags",
          "[ui][document]") {
    auto const text = [](std::string_view spans) {
        return document(R"({"kind": "text", "spans": )" + std::string{spans} + "}");
    };
    CHECK(refusal(text(R"({"lit": ["Lot ", {"text": "L-1", "mono": true}]})")) == "loads");
    CHECK(refusal(text(R"({"lit": 7})")) == "/view/spans: `spans` is a list of runs");
    CHECK(refusal(text(R"({"lit": [7]})")) == "/view/spans: a run is a string or a record with `text`");
    CHECK(refusal(text(R"({"lit": [{"strong": true}]})")) == "/view/spans: a run's record gives its `text`");
    CHECK(refusal(text(R"({"lit": [{"text": "x", "loud": true}]})")) ==
          "/view/spans: a run takes `text`, `strong`, `mono` and `tone`, not `loud`");
    CHECK(refusal(text(R"({"lit": [{"text": "x", "strong": 1}]})")) ==
          "/view/spans: a run's `strong` is true or false");
    CHECK(refusal(text(R"({"list": [{"lit": [1]}]})")) ==
          "/view/spans/list/0: a run is a string or a record with `text`");
    CHECK(refusal(text(R"({"list": [{"obj": {"text": "x", "loud": true}}]})")) ==
          "/view/spans/list/0/obj/loud: a run takes `text`, `strong`, `mono` and `tone`, not `loud`");
}

// Mutation: drop the read-only content check (an input inside an entry then loads).
TEST_CASE("ui document rules: only a list entry holds content, and only display kinds, at any depth",
          "[ui][document]") {
    auto const entry = [](std::string_view style, std::string_view child) {
        return document(std::string{R"({"kind": "button", "label": "Sample", "style": ")"} + std::string{style} +
                        R"(", "selected": false, "children": [)" + std::string{child} + "]}");
    };
    CHECK(refusal(entry("item", R"({"kind": "column", "children": [{"kind": "text", "text": "S-1"}]})")) == "loads");
    CHECK(refusal(entry("push", R"({"kind": "text", "text": "S-1"})")) ==
          "/view/children: only a list entry holds content; a push button has a label");
    CHECK(refusal(entry("item", R"({"kind": "column", "children": [{"kind": "textInput"}]})")) ==
          "/view/children/0/children/0: an entry's content is read-only; put the control beside the entry");
    CHECK(refusal(entry("item", R"({"kind": "switch", "on": 1, "cases": [{"when": 1,
        "children": [{"kind": "checkbox", "label": "c"}]}]})")) ==
          "/view/children/0/cases/0/children/0: an entry's content is read-only; put the control beside the entry");
}

// Mutation: let a text area take an emphasis (`prominent` then loads).
TEST_CASE("ui document rules: a text area takes no emphasis", "[ui][document]") {
    CHECK(refusal(document(R"({"kind": "textInput", "mode": "multiline", "emphasis": "normal"})")) == "loads");
    CHECK(refusal(document(R"({"kind": "textInput", "mode": "multiline", "emphasis": "prominent"})")) ==
          "/view/emphasis: a multiline input's size is its own; it takes no emphasis");
    CHECK(refusal(document(R"({"kind": "textInput", "emphasis": "prominent"})")) == "loads");
}

// Mutation: skip a key-value item's spans (a run without text then loads).
TEST_CASE("ui document rules: a key-value item's spans and a run record's flags are checked as written",
          "[ui][document]") {
    CHECK(refusal(document(R"({"kind": "keyValue", "items": {"list": [{"ref": "x"},
        {"obj": {"label": "Lot", "spans": {"lit": [{"strong": true}]}}}]}})",
                           R"("state": {"x": {"init": null}},)")) ==
          "/view/items/list/1/obj/spans: a run's record gives its `text`");
    CHECK(refusal(document(R"({"kind": "text", "spans": {"list": [{"obj": {"text": "x", "strong": 1}}]}})")) ==
          "/view/spans/list/0/obj/strong: a run's `strong` is true or false");
    CHECK(refusal(document(R"({"kind": "text", "spans": {"list": [{"obj": {"text": "x", "strong": {"ref": "s"}}}]}})",
                           R"("state": {"s": {"init": true}},)")) == "loads");
}

// Mutation: let a separator take a label (it then loads).
TEST_CASE("ui document rules: a menu's separator is true and alone, and its trigger keys need the button style",
          "[ui][document]") {
    auto const menu = [](std::string_view extra, std::string_view entry) {
        return document(std::string{R"({"kind": "menu", "items": [{"label": "One"}, )"} + std::string{entry} + "]" +
                        std::string{extra} + "}");
    };
    CHECK(refusal(menu("", R"({"separator": true})")) == "loads");
    CHECK(refusal(menu("", R"({"separator": false})")) ==
          "/view/items/1/separator: `separator` is `true`; leave it out for an entry");
    CHECK(refusal(menu("", R"({"separator": true, "label": "x"})")) ==
          "/view/items/1: a separator is a line between entries and takes no other key");
    CHECK(refusal(menu("", R"({"separator": true, "visible": false})")) ==
          "/view/items/1: a separator is a line between entries and takes no other key");
    CHECK(refusal(menu(R"(, "emphasis": "ghost")", R"({"label": "Two"})")) ==
          "/view/emphasis: `emphasis` is a button-style menu's trigger; give the menu `style: button`");
    CHECK(refusal(menu(R"(, "style": "button", "a11y": {"name": "More"})", R"({"label": "Two"})")) == "loads");
    CHECK(refusal(menu(R"(, "style": "button")", R"({"label": "Two"})"))
              .starts_with("/view: a button-style menu has a `label` or an `a11y` name"));
}

// Mutation: let the app document's formatting take any key (`time` then loads).
TEST_CASE("ui document rules: the app document's formatting holds a date and a date-and-time pattern",
          "[ui][document]") {
    auto const app = [](std::string_view formatting) {
        return std::string{R"({"vocab": "ui/1", "id": "app", "formatting": )"} + std::string{formatting} + "}";
    };
    CHECK(refusal(app(R"({"date": "dd-MMM-yyyy", "dateTime": "dd-MMM-yyyy HH:mm"})")) == "loads");
    CHECK(refusal(app(R"({"time": "HH:mm"})")) == "/formatting/time: `formatting` takes `date` and `dateTime`");
    CHECK(refusal(app(R"({"date": 7})")) == "/formatting/date: a date pattern is a string, such as `dd-MMM-yyyy`");
    CHECK(refusal(app(R"({"date": "dd-MM-yyyy HH:mm"})")) == "/formatting/date: a date pattern holds no time token");
}

// Mutation: derive a state's type from its init even when the document declares one (the `set` is then refused).
TEST_CASE("ui document rules: a state declared any keeps any beside its init", "[ui][document]") {
    char const* const button = R"({"kind": "button", "label": "x", "onClick": [{"set": "s", "value": "two"}]})";
    CHECK(refusal(document(button, R"("state": {"s": {"type": "any", "init": 2}},)")) == "loads");
    // A state with no type still takes its init's type.
    CHECK(refusal(document(button, R"("state": {"s": {"init": 2}},)")) != "loads");
}

// Mutation: drop the weight check from checkButtonValues (a made-up name loads).
TEST_CASE("ui document rules: a button's weight is a font weight name", "[ui][document]") {
    CHECK(refusal(document(R"({"kind": "button", "label": "x", "weight": "semi-bold"})")) == "loads");
    CHECK(refusal(document(R"({"kind": "button", "label": "x", "weight": "chunky"})")) ==
          "/view/weight: `chunky` is not a font weight name, such as `semi-bold`");
}

// Mutation: drop "display" or "small" from the loader's list of roles (the document is refused).
TEST_CASE("ui document rules: a text's role may be display or small, and no other new name", "[ui][document]") {
    CHECK(refusal(document(R"({"kind": "text", "text": "7", "role": "display"})")) == "loads");
    CHECK(refusal(document(R"({"kind": "text", "text": "x", "role": "small"})")) == "loads");
    CHECK(refusal(document(R"({"kind": "text", "text": "x", "role": "tiny"})")) ==
          "/view/role: `tiny` is not one of the values of `role`");
}

// Mutation: drop the `wrap` key from the row's or the forEach's keys (the accepted forms are then refused), or its
// axis check (the vertical forEach then loads).
TEST_CASE("ui document rules: wrap is a literal flag of a row and of a horizontal forEach", "[ui][document]") {
    auto const each = [](std::string const& extra) {
        return document(R"({"kind": "forEach", "rows": {"lit": []}, "key": {"row": "id"}, )" + extra +
                        R"("children": [{"kind": "text", "text": "x"}]})");
    };
    CHECK(refusal(document(R"({"kind": "row", "wrap": true, "children": []})")) == "loads");
    CHECK(refusal(document(R"({"kind": "row", "wrap": false, "children": []})")) == "loads");
    CHECK(refusal(document(R"({"kind": "row", "wrap": {"ref": "x"}, "children": []})")) ==
          "/view/wrap: `wrap` is a literal `true` or `false`");
    CHECK(refusal(document(R"({"kind": "column", "wrap": true, "children": []})")) ==
          "/view/wrap: only a row wraps; a column has no lines to continue on");
    CHECK(refusal(each(R"("axis": "horizontal", "wrap": true,)")) == "loads");
    CHECK(refusal(each(R"("axis": "vertical", "wrap": true,)")) ==
          "/view/wrap: `wrap` fills lines along a row; this `forEach`'s `axis` is not \"horizontal\"");
    CHECK(refusal(each(R"("axis": "vertical", "wrap": false,)")) == "loads");
}

// Mutation: drop the refusal (the forEach's gap is then silently overridden by the bar's), or make it apply at any
// depth (the forEach in the row is then refused).
TEST_CASE("ui document rules: a horizontal forEach directly in an action bar takes no gap", "[ui][document]") {
    auto const bar = [](std::string const& each) {
        return document(R"({"kind": "actionBar", "children": [)" + each + "]}");
    };
    auto const each = [](std::string const& extra) {
        return R"({"kind": "forEach", "rows": {"lit": []}, "key": {"row": "id"}, )" + extra +
               R"("children": [{"kind": "button", "label": "x"}]})";
    };
    CHECK(refusal(bar(each(R"("axis": "horizontal", "gap": 1,)"))) ==
          "/view/children/0/gap: an action bar's gap is the theme's `actions.gap`; set it there, not on the row");
    CHECK(refusal(bar(each(R"("axis": "horizontal",)"))) == "loads");
    CHECK(refusal(bar(each(R"("axis": "vertical", "gap": 1,)"))) == "loads");
    CHECK(refusal(bar(R"({"kind": "row", "children": [)" + each(R"("axis": "horizontal", "gap": 1,)") + "]}")) ==
          "loads");
    CHECK(refusal(document(each(R"("axis": "horizontal", "gap": 1,)"))) == "loads");
    // No axis is vertical; an axis that is no name is refused for itself, not as a gap.
    CHECK(refusal(bar(each(R"("gap": 1,)"))) == "loads");
    CHECK_FALSE(refusal(bar(each(R"("axis": 3, "gap": 1,)"))).contains("/gap"));
    // A child that is no forEach is left alone.
    CHECK(refusal(bar(R"({"kind": "button", "label": "x"})")) == "loads");
}

// Mutation: drop `divided` from the container keys (a column then refuses it), or its refusals on a row and on a
// horizontal forEach.
TEST_CASE(
    "ui document rules: divided is a column's and a vertical forEach's, and gap is a panel's, dialog's and "
    "collapsible's",
    "[ui][document]") {
    auto const each = [](std::string const& extra) {
        return document(R"({"kind": "forEach", "rows": {"lit": []}, "key": {"row": "id"}, )" + extra +
                        R"("children": [{"kind": "text", "text": "x"}]})");
    };
    CHECK(refusal(document(R"({"kind": "column", "divided": true, "children": []})")) == "loads");
    CHECK(refusal(document(R"({"kind": "column", "divided": {"ref": "x"}, "children": []})")) ==
          "/view/divided: `divided` is a literal `true` or `false`");
    CHECK(refusal(document(R"({"kind": "row", "divided": true, "children": []})")) == "loads");
    CHECK(refusal(document(R"({"kind": "row", "divided": true, "wrap": true, "children": []})")) ==
          "/view/divided: a wrapping row has no single line to rule between; `divided` is for a row that does not "
          "`wrap`");
    CHECK(refusal(each(R"("divided": true,)")) == "loads");
    CHECK(refusal(each(R"("axis": "horizontal", "divided": true,)")) ==
          "/view/divided: `divided` draws rules between rows of a column; this `forEach`'s `axis` is \"horizontal\"");
    CHECK(refusal(document(R"({"kind": "panel", "gap": 1, "children": []})")) == "loads");
    CHECK(refusal(document(R"({"kind": "collapsible", "gap": 0, "children": []})")) == "loads");
    CHECK(refusal(document(R"({"kind": "dialog", "gap": 4, "children": []})")) == "loads");
}

// What a row-scoped node reads per row before the row's scope exists: a `forEach`'s, a table's and a tree's `key`, a
// tree's `nested`, a table column's `sortBy` and a table group's `by`. Each reads `row` and the enclosing names, and
// one that reads a name the node's own `scope` declares is refused, an outer name it shadows included, rather than
// read as null for every row. The same expressions over `row` or an outer name load.
// Mutation: check a row key in the row's scope -> a key reading the row's `let` loads.
TEST_CASE("ui document rules: a row key reads no name its own row scope declares", "[ui][document]") {
    std::string_view const scope = R"("scope": {"let": {"id": {"row": "code"}}})";
    std::string const top = R"("state": {"outer": {"init": "x"}, "id": {"init": "shadowed"}},)";
    auto const forEach = [&](std::string_view key) {
        return document(R"({"kind": "forEach", "rows": {"lit": []}, )" + std::string{scope} + R"(, "key": )" +
                            std::string{key} + R"(, "children": [{"kind": "text", "text": {"ref": "id"}}]})",
                        top);
    };
    auto const table = [&](std::string_view extra) {
        return document(R"({"kind": "table", "rows": {"lit": []}, )" + std::string{scope} +
                            R"(, "columns": [{"id": "a", "label": "A", "sortable": true)" + std::string{extra} + "}",
                        top);
    };
    auto const tree = [&](std::string_view extra) {
        return document(R"({"kind": "tree", "rows": {"lit": []}, "label": "Parts", )" + std::string{scope} +
                            std::string{extra} + R"(, "children": [{"kind": "text", "text": {"ref": "id"}}]})",
                        top);
    };
    std::string_view const reason = "is read before its row's scope exists";
    for (std::string_view const read : {R"({"ref": "id"})", R"({"fn": "concat", "args": [{"ref": "id"}, "-"]})"}) {
        CAPTURE(read);
        CHECK(refusal(forEach(read)).contains(reason));
        CHECK(refusal(table(R"(}], "key": )" + std::string{read} + "")).contains(reason));
        CHECK(refusal(table(R"(, "sortBy": )" + std::string{read} + "}]")).contains(reason));
        CHECK(refusal(table(R"(}], "group": {"by": )" + std::string{read} +
                            R"(, "heading": {"kind": "text", "text": "g"}})"))
                  .contains(reason));
        CHECK(refusal(tree(R"(, "key": )" + std::string{read})).contains(reason));
        CHECK(refusal(tree(R"(, "nested": )" + std::string{read})).contains(reason));
    }
    for (std::string_view const read : {R"({"row": "code"})", R"({"ref": "outer"})"}) {
        CAPTURE(read);
        CHECK(refusal(forEach(read)) == "loads");
        CHECK(refusal(table(R"(}], "key": )" + std::string{read} + "")) == "loads");
        CHECK(refusal(table(R"(, "sortBy": )" + std::string{read} + "}]")) == "loads");
        CHECK(refusal(tree(R"(, "key": )" + std::string{read})) == "loads");
    }
}

// Mutations: leave `ready` out of the element graph (a dialog's field shown once the dialog is ready loads); follow no
// state from an element (the state and the panel read each other).
TEST_CASE("ui document rules: ready and a state's init are in the graph of the element values",
          "[ui][document][cycle]") {
    auto const dialog = [](std::string_view field) {
        return document(R"({"kind": "dialog", "id": "d", "title": "D", "children": [)" + std::string{field} + "]}");
    };
    CHECK(refusal(dialog(R"({"kind": "textInput", "id": "b", "required": true, "visible": {"ref": "d.ready"}})"))
              .contains("d.ready"));
    CHECK(refusal(dialog(R"({"kind": "column", "visible": {"ref": "d.ready"}, "children": [
              {"kind": "textInput", "id": "b", "required": true}]})"))
              .contains("d.ready"));
    // A text has nothing to be ready about, so it may wait for the dialog.
    CHECK(refusal(dialog(R"({"kind": "textInput", "id": "b", "required": true},
              {"kind": "text", "text": "done", "visible": {"ref": "d.ready"}})")) == "loads");
    CHECK(refusal(document(R"({"kind": "text", "id": "panel", "text": "p", "visible": {"ref": "open"}})",
                           R"("state": {"open": {"init": {"ref": "panel.visible"}}},)"))
              .contains("panel.visible"));
}

// Mutation: follow a chain of any length (each entry is a frame, and a long one ends the process).
TEST_CASE("ui document rules: a chain of names has a bound", "[ui][document][cycle]") {
    auto const lets = [](std::size_t count) {
        std::string text = R"("let": {)";
        for (std::size_t at = 0; at + 1 < count; ++at) {
            text += R"("a)" + std::to_string(at) + R"(": {"ref": "a)" + std::to_string(at + 1) + R"("}, )";
        }
        return text + R"("a)" + std::to_string(count - 1) + R"(": 1},)";
    };
    std::string const view = R"({"kind": "text", "text": "x"})";
    CHECK(refusal(document(view, lets(64))) == "loads");
    CHECK(refusal(document(view, lets(65))).contains("64"));
    CHECK(refusal(document(view, lets(5000))).contains("64"));
    auto const elements = [](std::size_t count) {
        std::string text = R"({"kind": "column", "children": [)";
        for (std::size_t at = 0; at + 1 < count; ++at) {
            text += R"({"kind": "text", "text": "x", "id": "a)" + std::to_string(at) + R"(", "visible": {"ref": "a)" +
                    std::to_string(at + 1) + R"(.visible"}}, )";
        }
        return text + R"({"kind": "text", "text": "x", "id": "a)" + std::to_string(count - 1) + R"("}]})";
    };
    CHECK(refusal(document(elements(20))) == "loads");
    CHECK(refusal(document(elements(4000))).contains("64"));
}

// Mutation: accept the declaration (nothing declares it at run time, so its use finds no name).
TEST_CASE("ui document rules: a grid over a form declares nothing", "[ui][document][grid]") {
    std::string const grid = R"({"kind": "column", "children": [
        {"kind": "form", "id": "f", "model": "sample", "action": "Lims_RecordSpecimens"},
        {"kind": "table", "form": "f", "field": "specimens", "columns": [{"field": "label"}])";
    CHECK(refusal(document(grid + "}]}", kModels)) == "loads");
    CHECK(refusal(document(grid + R"(, "scope": {"mutations": {"go": {"model": "sample", "action": "Lims_Do"}}}}]})",
                           kModels))
              .contains("/view/children/1/mutations"));
}
