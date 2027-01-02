// SPDX-License-Identifier: Apache-2.0

// Rules of the loader where one document breaks a rule and the document beside it only nearly does: each is refused at
// the key that breaks it, with its reason, or loads.

#include <catch2/catch_test_macros.hpp>
#include <initializer_list>
#include <memory>
#include <morph/ui/document.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// NOLINTBEGIN(modernize-use-designated-initializers): tables of cases, one per line.

namespace {

namespace ui = morph::ui;

// Two actions of one model: a query that lists `id` and `name`, and a command that updates a record.
ui::Catalog catalog() {
    ui::Catalog out;
    out.model = [](std::string_view type) {
        return type == "M" ? std::optional{ui::ModelInfo{.stateless = true}} : std::nullopt;
    };
    out.action = [](std::string_view action) -> std::optional<ui::ActionInfo> {
        ui::ActionInfo info;
        info.modelType = "M";
        if (action == "List" || action == "Table.Rows" || action == "Table.Rows.describe" || action == "Table.Half") {
            info.listFields = {"items"};
            info.calculatedFields = {"total"};
            return info;
        }
        if (action == "Save" || action == "Check" || action == "Broken" || action == "Plain") {
            info.effects = std::vector<ui::ActionEffect>{};
            if (action == "Save") {
                info.effects->push_back({.kind = "updates", .record = "sample"});
                info.effects->push_back({.kind = "changesInstance", .record = {}});
            } else {
                info.effects.reset();
            }
            return info;
        }
        return std::nullopt;
    };
    out.schema = [](std::string_view action) -> std::optional<std::string> {
        if (action == "Save" || action == "Check") {
            return R"({"type":"object","properties":{
                "name":{"type":"string","x-order":0},
                "rows":{"type":"array","x-order":1,"items":{"type":"object","properties":{"a":{"type":"string"}}}},
                "one":{"type":"object","x-order":2,"properties":{"definition":{"type":"string"}}},
                "two":{"type":"object","x-order":3,"properties":{"definition":{"type":"string"},
                       "version":{"type":"integer"}}},
                "vals":{"type":"object","x-order":4,"properties":{"definition":{"type":"string"},
                        "version":{"type":"integer"},"fields":{"type":"string"}}}}})";
        }
        if (action == "Broken") {
            return "not a schema";
        }
        return std::nullopt;
    };
    return out;
}

constexpr std::string_view kScope =
    R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "s": {"init": "x"}, "l": {"init": {"lit": []}}},)"
    R"("queries": {"q": {"model": "m", "action": "List"}},)"
    R"("mutations": {"save": {"model": "m", "action": "Save"}},)";

std::string refusal(std::string_view view, std::string_view top = kScope) {
    std::string const text =
        R"({"vocab": "ui/1", "id": "r", )" + std::string{top} + R"( "view": )" + std::string{view} + "}";
    auto const loaded = ui::loadDocumentText(text, ui::LoadOptions{.catalog = catalog()});
    return loaded ? std::string{"loads"} : loaded.error().path + ": " + loaded.error().reason;
}

struct Pair {
    std::string_view view;
    std::string_view outcome;
};

void checkEach(std::initializer_list<Pair> pairs, std::string_view top = kScope) {
    for (Pair const& each : pairs) {
        INFO(each.view);
        CHECK(refusal(each.view, top) == each.outcome);
    }
}

}  // namespace

// Mutation: in `checkBoxOrder`, compare each part with the first only; a `q3` below `y` loads.
TEST_CASE("ui document near misses: a chart", "[ui][document][chart]") {
    checkEach({
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "y": 2, "style": "box", "low": 1, "q1": {"ref": "n"}, "q3": 3, "high": 4}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "y": 2, "style": "box", "low": 1, "q1": 1, "q3": 1, "high": 4}]})",
         "/view/series/0/q3: a box's `low`, `q1`, `y`, `q3` and `high` ascend"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "y": 2, "label": "a", "style": "box", "low": 1, "q1": 1, "q3": 3, "high": 4}, {"points": {"lit": []}, "label": "b", "style": "histogram", "y": {"row": "v"}, "from": {"row": "a"}, "to": {"row": "b"}}]})",
         "/view/series/1: a `histogram` series gives each bin's lower edge as `x` and its upper edge as `xTo`"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "y": 2, "style": "box", "low": 1, "q1": 1, "q3": 3, "high": 4, "label": "a"}, {"points": {"lit": []}, "y": 1, "label": "b", "style": "bars"}]})",
         "/view/series/0/style: a `box` series is not drawn beside `bars` or `histogram` series"},
        {R"({"kind": "chart", "summary": "s", "series": []})", "/view/series: a chart draws 1 to 4 series"},
        {R"({"kind": "chart", "summary": "s", "xScale": "log", "series": []})",
         "/view/series: a chart draws 1 to 4 series"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "yMin": "a", "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "lines": [{"value": 1, "style": "solid"}, {"value": 1, "style": "dashed"}, {"value": 1, "style": "dotted"}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "lines": [{"value": 1, "style": "wavy"}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/lines/0/style: `style` is `solid`, `dashed` or `dotted`"},
    });
}

// Mutation: in `checkImageRegions`, drop the check of `x`; a region without it loads.
TEST_CASE("ui document near misses: an image's regions", "[ui][document][image]") {
    checkEach({
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": "none"})",
         "/view/regions: an image's `regions` is a list of `{id, x, y, width, height, label}` records"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "a", "x": 1, "y": 1, "width": 1, "height": 1, "label": "a"}]}})",
         "loads"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"x": 1, "y": 1, "width": 1, "height": 1}]}})",
         "/view/regions: a region is a record with a text `id` and numbers `x`, `y`, `width` and `height`"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": 3, "x": 1, "y": 1, "width": 1, "height": 1}]}})",
         "/view/regions: a region is a record with a text `id` and numbers `x`, `y`, `width` and `height`"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "", "x": 1, "y": 1, "width": 1, "height": 1}]}})",
         "/view/regions: a region is a record with a text `id` and numbers `x`, `y`, `width` and `height`"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "a", "y": 1, "width": 1, "height": 1}]}})",
         "/view/regions: a region is a record with a text `id` and numbers `x`, `y`, `width` and `height`"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "a", "x": 1, "y": "1", "width": 1, "height": 1}]}})",
         "/view/regions: a region is a record with a text `id` and numbers `x`, `y`, `width` and `height`"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "a", "x": 1, "y": 1, "height": 1}]}})",
         "/view/regions: a region is a record with a text `id` and numbers `x`, `y`, `width` and `height`"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "a", "x": 1, "y": 1, "width": 1}]}})",
         "/view/regions: a region is a record with a text `id` and numbers `x`, `y`, `width` and `height`"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "a", "x": 1, "y": 1, "width": 0, "height": 1}]}})",
         "/view/regions: a region's `width` and `height` are above 0"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"lit": [{"id": "a", "x": 1, "y": 1, "width": 1, "height": -1}]}})",
         "/view/regions: a region's `width` and `height` are above 0"},
        {R"({"kind": "image", "file": "a", "alt": "a", "regions": {"ref": "l"}})", "loads"},
    });
}

// Mutation: in `checkMenuItem`, ask only whether a separator has properties; one with `items` loads.
TEST_CASE("ui document near misses: a text's runs, a list entry's content and an overlay's size", "[ui][document]") {
    checkEach({
        {R"({"kind": "text", "spans": {"lit": [{"text": "a", "action": false}]}, "onAction": [{"set": "n", "value": 1}]})",
         "loads"},
        {R"({"kind": "text", "spans": {"lit": [{"text": "a", "action": true}]}, "onAction": [{"set": "n", "value": 1}]})",
         R"(/view/spans: an `action` run is the link of a banner whose `actionStyle` is "link"; at most one run of its spans takes it)"},
        {R"({"kind": "text", "spans": {"lit": [{"text": "a", "action": 3}]}, "onAction": [{"set": "n", "value": 1}]})",
         "/view/spans: a run's `action` is true or false"},
        {R"({"kind": "text", "spans": {"list": [{"obj": {"text": {"ref": "s"}, "action": true}}, {"obj": {"text": "b", "action": false}}, {"obj": {"text": "b", "action": {"lit": 3}}}]}, "onAction": [{"set": "n", "value": 1}]})",
         R"(/view/spans/list/0/obj/action: an `action` run is the link of a banner whose `actionStyle` is "link"; at most one run of its spans takes it)"},
        {R"({"kind": "text", "spans": {"list": [{"obj": {"text": {"ref": "s"}, "action": {"fn": "eq", "args": [{"ref": "n"}, 1]}, "strong": {"fn": "eq", "args": [{"ref": "n"}, 1]}, "tone": {"ref": "s"}}}]}, "onAction": [{"set": "n", "value": 1}]})",
         "loads"},
        {R"({"kind": "dialog", "open": true, "title": "t", "sizing": {"lit": {"width": {"fixed": 3}}}, "body": {"kind": "text", "text": "a"}})",
         "loads"},
        {R"({"kind": "dialog", "open": true, "title": "t", "sizing": {"lit": {"height": {"stretch": 3}}}, "body": {"kind": "text", "text": "a"}})",
         R"(/view/sizing: an overlay is sized by the frontend, not by its container; give it `{"fixed": n}` instead of `{"stretch": w}`)"},
        {R"({"kind": "dialog", "open": true, "title": "t", "sizing": {"lit": {"stretch": 1}}, "body": {"kind": "text", "text": "a"}})",
         R"(/view/sizing: an overlay is sized by the frontend, not by its container; give it `{"fixed": n}` instead of `{"stretch": w}`)"},
        {R"({"kind": "dialog", "open": true, "title": "t", "sizing": "content", "body": {"kind": "text", "text": "a"}})",
         "loads"},
        {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"label": "a", "onSelect": [{"set": "n", "value": 1}]}, {"separator": true}, {"separator": true, "label": "a"}]})",
         "/view/items/2: a separator is a line between entries and takes no other key"},
        {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": false, "label": "a"}]})",
         "/view/items/0/separator: `separator` is `true`; leave it out for an entry"},
        {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "keys": "Ctrl+A"}]})",
         "/view/items/0: a separator is a line between entries and takes no other key"},
        {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "onSelect": [{"set": "n", "value": 1}]}]})",
         "loads"},
        {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "items": [{"label": "a"}]}]})",
         "/view/items/0: a separator is a line between entries and takes no other key"},
        {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "testId": "a"}]})",
         "loads"},
        {R"({"kind": "menu", "items": [{"heading": true, "label": "a", "visible": {"ref": "s"}}, {"label": "b"}]})",
         "/view/items/0/visible: `visible` is string; expected bool"},
        {R"({"kind": "menu", "items": [{"heading": true, "label": "a", "visible": false}, {"label": "b"}]})", "loads"},
        {R"({"kind": "menu", "items": [{"heading": false, "label": "a"}]})",
         "/view/items/0/heading: `heading` is `true`; leave it out for an entry"},
        {R"({"kind": "menu", "items": [{"heading": true}, {"label": "b"}]})",
         "/view/items/0: a heading has a `label`, the text that names the entries after it"},
        {R"({"kind": "menu", "items": [{"heading": true, "label": "a", "onClick": [{"set": "n", "value": 1}]}]})",
         "/view/items/0: a heading takes no other key than `label` and `visible`"},
        {R"({"kind": "menu", "items": [{"heading": true, "label": "a", "enabled": false}]})",
         "/view/items/0: a heading takes no other key than `label` and `visible`"},
        {R"({"kind": "menu", "items": [{"heading": true, "separator": true, "label": "a"}]})",
         "/view/items/0: a heading takes no other key than `label` and `visible`"},
    });
}

// Mutation: in `checkColumnPart`, take 19 decimals; in `checkKindRules`, take any literal `mode`.
TEST_CASE("ui document near misses: a table's columns, keys and mode", "[ui][document][table]") {
    checkEach({
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "field": "a", "decimals": 18}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "decimals": 19}]})",
         "/view/columns/0/decimals: `decimals` is a literal integer, 0 to 18"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "decimals": -1}]})",
         "/view/columns/0/decimals: `decimals` is a literal integer, 0 to 18"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "decimals": "2"}]})",
         "/view/columns/0/decimals: `decimals` is a literal integer, 0 to 18"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "decimals": {"ref": "n"}}]})",
         "/view/columns/0/decimals: `decimals` is a literal integer, 0 to 18"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"ref": "own"}, "state": {"own": {"init": 1}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key: `own` does not resolve in this scope"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"obj": {"k": {"ref": "own"}}}, "state": {"own": {"init": 1}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key/obj/k: `own` does not resolve in this scope"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"obj": {"k": {"row": "id"}}}, "state": {"own": {"init": 1}}, "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
        {R"({"kind": "forEach", "items": {"ref": "l"}, "key": {"count": [{"ref": "l"}, {"as": "own", "where": {"eq": [{"ref": "own"}, 1]}}]}, "state": {"own": {"init": 1}}, "template": {"kind": "text", "text": "a"}})",
         "/view: `rows` is required on `forEach`"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "mode": "server", "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
        {R"({"kind": "table", "model": "m", "action": "List", "mode": "server"})",
         "/view: a table over an action needs a query member marked x-table"},
        {R"({"kind": "table", "model": "m", "action": "List", "mode": "client"})",
         "/view/mode: a model-backed table sorts, filters and pages on the server; its `mode` is `server`"},
        {R"({"kind": "table", "model": "m", "action": "List", "mode": {"ref": "s"}})",
         "/view/mode: a model-backed table sorts, filters and pages on the server; its `mode` is `server`"},
        {R"({"kind": "table", "model": "m", "action": "List", "columns": {"ref": "l"}})",
         "/view/columns: `columns` is an expression only on a table over `rows`; a model's table and a form's grid "
         "list their columns, whose ids are the described columns' or the record's members'"},
        {R"({"kind": "table", "model": "m", "action": "List", "table": "Rows"})",
         "/view: a table names a `table` or an `action`, not both"},
        {R"({"kind": "table", "table": "Rows"})",
         "/view: `table` names one of a model's tables; give the table its `model`"},
        {R"({"kind": "table", "model": "m", "action": "List", "layoutRows": [{"cells": []}]})",
         "/view/layoutRows/0/cells: a part of a node is an object"},
        {R"({"kind": "table"})", "/view: a table takes `rows`, or a `model` and `action`"},
    });
}

// Mutation: in `checkFormDerive`, take a debounce below 0.
TEST_CASE("ui document near misses: a form's derive, debounce and schema", "[ui][document][form]") {
    checkEach({
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "derive": "Check"})", "loads"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "derive": "Save"})",
         "/view/derive: a form derives through an action that declares no effects; `Save` declares `updates sample`, "
         "`changesInstance`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "derive": "Absent"})",
         "/view/derive: the action `Absent` is not in the catalog"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "derive": "Check", "deriveDebounce": 0})",
         "loads"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "derive": "Check", "deriveDebounce": -1})",
         "/view/deriveDebounce: `deriveDebounce` is a literal count of milliseconds, 0 or more"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "derive": "Check", "deriveDebounce": "10"})",
         "/view/deriveDebounce: `deriveDebounce` is a literal count of milliseconds, 0 or more"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "derive": "Check", "deriveDebounce": {"ref": "n"}})",
         "/view/deriveDebounce: `deriveDebounce` is a literal count of milliseconds, 0 or more"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "vals"}, {"kind": "table", "form": "f", "field": "rows", "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "rows", "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "name", "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "/view/children/1/field: `name` is not a list of records of the form of `Save`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "rows", "columns": [{"id": "a", "label": "A", "field": "zz"}]}]})",
         "/view/children/1/columns/0/field: `zz` names no member of `rows`"},
    });
}

// Mutation: in `checkFormSchema`, ask for `definition` alone; `one` is taken for the values.
TEST_CASE("ui document near misses: where a runtime schema's values go", "[ui][document][form]") {
    checkEach({
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "vals"})",
         "loads"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "one"})",
         "/view/into: `one` of `Save` is not a DefinitionValues: an object of `definition`, `version` and `fields`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "two"})",
         "/view/into: `two` of `Save` is not a DefinitionValues: an object of `definition`, `version` and `fields`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "name"})",
         "/view/into: `name` of `Save` is not a DefinitionValues: an object of `definition`, `version` and `fields`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "rows"})",
         "/view/into: `rows` of `Save` is not a DefinitionValues: an object of `definition`, `version` and `fields`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "zz"})",
         "/view/into: `zz` is not a member of `Save`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Broken", "schema": {"ref": "s"}, "into": "vals"})",
         "loads"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Plain", "schema": {"ref": "s"}, "into": "vals"})",
         "loads"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}})",
         "/view: a form with a `schema` names the action member its values go `into`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "into": "vals"})",
         "/view/into: `into` names where a `schema` form's values go; give the `schema`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "with": {"obj": {}}})",
         "/view/with: `with` gives a `schema` form's other members; give the `schema`"},
        {R"({"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "vals", "derive": "Check"})",
         "/view/derive: a form with a `schema` takes no `derive`"},
    });
}

// Mutation: in `checkFixedGrid`, take a block without the table's `form`.
TEST_CASE("ui document near misses: a fixed grid's rows, blocks and columns", "[ui][document][table]") {
    checkEach({
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "unit": "kg"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A", "field": "name"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]}]})",
         "/view/children/1/columns/0: a fixed grid's cells name their fields and values; its columns name neither"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A", "value": {"ref": "n"}}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]}]})",
         "/view/children/1/columns/0: a fixed grid's cells name their fields and values; its columns name neither"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": {"ref": "l"}, "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]}]})",
         "/view/children/1/columns: a fixed grid's `columns` are a list of column parts"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "g", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]}]})",
         "/view/children/1/form: `g` is not a form of this scope"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "n", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]}]})",
         "/view/children/1/form: `n` is not a form of this scope"},
        {R"({"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]})",
         "/view/form: `f` is not a form of this scope"},
        {R"({"kind": "table", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"value": 1}}}]})",
         "loads"},
        {R"({"kind": "table", "model": "m", "action": "List", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]})",
         "/view/layoutRows: a fixed grid's rows are its `layoutRows`; a model's table takes none"},
        {R"({"kind": "table", "model": "m", "table": "Rows", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name"}}}]})",
         "/view/layoutRows: a fixed grid's rows are its `layoutRows`; a model's table takes none"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "rows", "rows": [{"key": "r", "cells": {"a": {"field": "a"}}}]}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "name", "rows": [{"key": "r", "cells": {"a": {"field": "a"}}}]}]}]})",
         "/view/children/1/layoutRows/0/forEach: `name` is not a list of records of the form"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "zz", "rows": [{"key": "r", "cells": {"a": {"field": "a"}}}]}]}]})",
         "/view/children/1/layoutRows/0/forEach: `zz` is not a list of records of the form"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "rows"}]}]})",
         "/view/children/1/layoutRows/0/rows: a block repeats its `rows`, and gives none"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "rows", "key": "k", "rows": [{"key": "r"}]}]}]})",
         "/view/children/1/layoutRows/0: a block's `forEach` repeats its `rows`; it takes no `key`, `label` or "
         "`cells`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "rows", "label": "k", "rows": [{"key": "r"}]}]}]})",
         "/view/children/1/layoutRows/0: a block's `forEach` repeats its `rows`; it takes no `key`, `label` or "
         "`cells`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "rows", "cells": {"a": {"field": "a"}}, "rows": [{"key": "r"}]}]}]})",
         "/view/children/1/layoutRows/0: a block's `forEach` repeats its `rows`; it takes no `key`, `label` or "
         "`cells`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "rows", "rows": [{"forEach": "rows", "rows": []}]}]}]})",
         "/view/children/1/layoutRows/0/rows/0/forEach: a block's rows are rows; a block holds no block"},
        {R"({"kind": "table", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"forEach": "rows", "rows": [{"key": "r"}]}]})",
         "/view/layoutRows/0/forEach: a block repeats rows of a form's collection; give the table its `form`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "zz"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a/field: `zz` is not a field of the form of `Save`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"zz": {"field": "name"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/zz: a fixed grid's cells are named by the table's column ids; `zz` is "
         "not one"},
    });
}

// Mutation: in `checkModelTable`, ask for the table's rows alone; `Half`, which describes nothing, loads.
TEST_CASE("ui document near misses: a model's table, a kept arrangement and a band", "[ui][document][table]") {
    checkEach({
        {R"({"kind": "table", "model": "m", "table": "Rows"})", "loads"},
        {R"({"kind": "table", "model": "m", "table": "Half"})", "/view: the table `Half` is not in the catalog"},
        {R"({"kind": "table", "model": "m", "table": "None"})", "/view: the table `None` is not in the catalog"},
        {R"({"kind": "table", "model": "x", "table": "None"})", "/view/model: `x` is not a model alias of this scope"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "persist": true, "columns": [{"id": "a", "label": "A"}]})",
         "/view/persist: a table over `rows` needs an `id` to persist its arrangement"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "persist": false, "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "persist": {"ref": "s"}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/persist: `persist` is a literal: true, false or a name"},
        {R"({"kind": "table", "id": "t", "rows": {"ref": "l"}, "persist": {"ref": "s"}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/persist: `persist` is a literal: true, false or a name"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "bands": [{"label": "b", "columns": {"lit": ["a"]}}], "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "bands": [{"label": "b", "columns": {"ref": "l"}}], "columns": [{"id": "a", "label": "A"}]})",
         "/view/bands/0/columns: a band's `columns` is a literal list of its columns' ids"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "bands": [{"label": "b", "columns": "a"}], "columns": [{"id": "a", "label": "A"}]})",
         "/view/bands/0/columns: a band's `columns` is a literal list of its columns' ids"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "bands": [{"label": "b", "columns": {"lit": [1]}}], "columns": [{"id": "a", "label": "A"}]})",
         "/view/bands/0/columns: a band's `columns` is a literal list of its columns' ids"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "bands": [{"label": "b"}], "columns": [{"id": "a", "label": "A"}]})",
         "/view/bands/0: `columns` is required on `band`"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "bands": [{"label": "b", "columns": {"lit": ["zz"]}}], "columns": [{"id": "a", "label": "A"}]})",
         "/view/bands: band `b` names `zz`, which is not a column of the table"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "bands": [{"label": "b", "columns": {"lit": ["zz"]}}], "columns": {"ref": "l"}})",
         "loads"},
    });
}

// Mutation: in `checkPlacements`, let a panel place its children.
TEST_CASE("ui document near misses: where a child places itself, and what an element reads of itself",
          "[ui][document]") {
    checkEach({
        {R"({"kind": "column", "children": [{"kind": "text", "text": "a", "alignSelf": "end"}]})", "loads"},
        {R"({"kind": "panel", "children": [{"kind": "text", "text": "a", "alignSelf": "end"}]})",
         "/view/children/0/alignSelf: `alignSelf` places a node in its row, column or grid"},
        {R"({"kind": "actionBar", "children": [{"kind": "button", "label": "a", "alignSelf": "end"}]})", "loads"},
        {R"({"kind": "panel", "children": [{"kind": "text", "text": "a", "bleed": true}]})", "loads"},
        {R"({"kind": "row", "children": [{"kind": "text", "text": "a", "bleed": true}]})",
         "/view/children/0/bleed: `bleed` is a child's of a column, a panel or a tab"},
        {R"({"kind": "tabs", "items": [{"id": "t", "label": "T", "children": [{"kind": "text", "text": "a", "bleed": true}]}]})",
         "loads"},
        {R"({"kind": "forEach", "rows": {"ref": "l"}, "template": {"kind": "text", "text": "a", "alignSelf": "end"}})",
         "loads"},
        {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "text", "text": "a", "alignSelf": "end"}], "empty": [{"kind": "text", "text": "a", "alignSelf": "end"}]})",
         "loads"},
        {R"({"kind": "pageRegion", "anchor": "top", "children": []})", "/view: a page region belongs in a page"},
        {R"({"kind": "row", "children": [{"kind": "pageRegion", "anchor": "top", "children": []}]})",
         "/view/children/0: a page region belongs in a page"},
        {R"({"kind": "row", "children": [{"kind": "select", "id": "a", "options": {"ref": "l"}, "selected": {"ref": "s"}, "enabled": {"ref": "a.selectedOption"}}]})",
         "loads"},
        {R"({"kind": "row", "children": [{"kind": "table", "id": "t", "rows": {"ref": "l"}, "columns": [{"id": "a", "label": "A"}], "visible": {"ref": "t.pageCount"}}]})",
         "loads"},
        {R"({"kind": "row", "children": [{"kind": "checkbox", "id": "c", "label": "c", "checked": {"ref": "c.checked"}}]})",
         "/view/children/0/checked: the element values form a cycle: c.value → c.value"},
        {R"({"kind": "row", "children": [{"kind": "textInput", "id": "c", "value": {"ref": "s"}, "errors": {"ref": "c.valid"}}]})",
         "/view/children/0/errors: the element values form a cycle: c.errors → c.errors"},
        {R"({"kind": "row", "children": [{"kind": "textInput", "id": "c", "value": {"ref": "s"}, "errors": {"ref": "c.shownErrors"}}]})",
         "/view/children/0/errors: the element values form a cycle: c.errors → c.errors"},
        {R"({"kind": "row", "children": [{"kind": "textInput", "id": "c", "value": {"ref": "s"}, "enabled": {"ref": "c.value"}}]})",
         "loads"},
        {R"({"kind": "row", "children": [{"kind": "textInput", "id": "c", "value": {"ref": "s"}, "visible": {"fn": "isEmpty", "args": [{"map": {"ref": "l"}, "as": "c", "to": {"ref": "c.visible"}}]}}]})",
         "loads"},
        {R"({"kind": "row", "children": [{"kind": "textInput", "id": "c", "value": {"ref": "s"}, "visible": {"fn": "isEmpty", "args": [{"map": {"ref": "l"}, "as": "d", "to": {"ref": "c.visible"}}]}}]})",
         "/view/children/0/visible: the element values form a cycle: c.visible → c.visible"},
        {R"({"kind": "row", "children": [{"kind": "textInput", "id": "c", "value": {"ref": "s"}, "visible": {"fn": "isEmpty", "args": [{"obj": {"a": {"ref": "c.visible"}}}]}}]})",
         "/view/children/0/visible/args/0: argument 1 of `isEmpty` is record, which it does not take"},
    });
}

// Mutation: compare the lookups a record holds with those of the new catalog without the count (`hasView` alone).
TEST_CASE("ui document near misses: a load is repeated only against a catalog that answers as before",
          "[ui][document][reload]") {
    std::string const text = R"({"vocab": "ui/1", "id": "r", )" + std::string{kScope} +
                             R"( "view": {"kind": "table", "model": "m", "table": "Rows"}})";
    auto const record = std::make_shared<ui::LoadRecord>();
    record->text = text;
    REQUIRE(ui::loadDocumentText(text, ui::LoadOptions{.catalog = ui::recordingCatalog(catalog(), record)}));
    CHECK(ui::loadRepeats(*record, text, catalog()));
    CHECK_FALSE(ui::loadRepeats(*record, text + " ", catalog()));
    auto const differs = [&](auto change) {
        ui::Catalog other = catalog();
        change(other);
        return !ui::loadRepeats(*record, text, other);
    };
    CHECK(differs([](ui::Catalog& it) { it.model = nullptr; }));
    CHECK(differs([](ui::Catalog& it) { it.action = nullptr; }));
    CHECK(differs([](ui::Catalog& it) { it.schema = nullptr; }));
    CHECK(differs([](ui::Catalog& it) { it.view = [](std::string_view) { return std::optional<std::string>{}; }; }));
    CHECK(differs([](ui::Catalog& it) { it.wizard = [](std::string_view) { return std::optional<std::string>{}; }; }));
    CHECK(differs([](ui::Catalog& it) {
        it.model = [](std::string_view) { return std::optional{ui::ModelInfo{.stateless = false}}; };
    }));
    CHECK(differs(
        [](ui::Catalog& it) { it.action = [](std::string_view) { return std::optional<ui::ActionInfo>{}; }; }));
}

// NOLINTEND(modernize-use-designated-initializers)
