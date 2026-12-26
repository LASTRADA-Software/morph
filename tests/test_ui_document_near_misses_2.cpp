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
    if (!loaded) {
        return loaded.error().path + ": " + loaded.error().reason;
    }
    std::string said = "loads";
    for (ui::LoadWarning const& warning : loaded->warnings) {
        said += "; warns " + warning.path + ": " + warning.text;
    }
    return said;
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

// `kScope` with a flag beside its states.
constexpr std::string_view kFlagScope =
    R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "s": {"init": "x"}, "k": {"init": true},)"
    R"("l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}},)"
    R"("mutations": {"save": {"model": "m", "action": "Save"}},)";

}  // namespace

// Mutation: in `valueSourceOf`, take `visible` for a value no property decides; a text that shows itself loads.
TEST_CASE("ui document near misses: what one element's properties read of another", "[ui][document]") {
    checkEach(
        {
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.visible"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.enabled"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.dirty"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.errors"}}]})",
             "/view/children/1/visible: `visible` is list<string>; expected bool"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.valid"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.shownErrors"}}]})",
             "/view/children/1/visible: `visible` is list<string>; expected bool"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.value"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.ready"}}]})",
             "/view/children/1/visible: the textInput `a` has no value `ready`"},
            {R"({"kind": "column", "children": [{"kind": "textInput", "id": "a", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.zz"}}]})",
             "/view/children/1/visible: the textInput `a` has no value `zz`"},
            {R"({"kind": "column", "children": [{"kind": "checkbox", "id": "a", "label": "c", "checked": {"ref": "k"}, "onChange": [{"set": "k", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.checked"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "select", "id": "a", "options": {"ref": "l"}, "selected": {"ref": "s"}, "onSelect": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.selected"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "select", "id": "a", "options": {"ref": "l"}, "selected": {"ref": "s"}, "onSelect": [{"set": "s", "value": {"ref": "event"}}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.selectedOption"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "dialog", "id": "a", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "text", "text": "a"}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.open"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "dialog", "id": "a", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "text", "text": "a"}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.ready"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "table", "id": "a", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "c", "label": "C"}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.viewCount"}}]})",
             "/view/children/1/visible: `visible` is int; expected bool"},
            {R"({"kind": "column", "children": [{"kind": "table", "id": "a", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "c", "label": "C"}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.page"}}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "table", "id": "a", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "c", "label": "C"}]}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.selectedOption"}}]})",
             "/view/children/1/visible: the table `a` has no value `selectedOption`"},
            {R"({"kind": "column", "children": [{"kind": "table", "id": "a", "model": "m", "table": "Rows"}, {"kind": "text", "id": "b", "text": "x", "visible": {"ref": "a.viewCount"}}]})",
             "/view/children/1/visible: `visible` is int; expected bool"},
            {R"({"kind": "text", "id": "a", "text": "x", "visible": {"fn": "isEmpty", "args": [{"filter": {"ref": "l"}, "as": "a", "where": {"ref": "a.visible"}}]}})",
             "loads"},
            {R"({"kind": "text", "id": "a", "text": "x", "visible": {"if": [{"ref": "k"}, {"ref": "a.enabled"}, {"ref": "a.visible"}]}})",
             "/view/visible: the element values form a cycle: a.visible → a.visible"},
        },
        kFlagScope);
}

// Mutation: in `readyPartEdges`, leave out a part's checks; a switch's case whose check reads its dialog's readiness
// loads.
TEST_CASE("ui document near misses: what holds a dialog's readiness back", "[ui][document][dialog]") {
    checkEach(
        {
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "errors": {"ref": "l"}}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": {"ref": "d.ready"}}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/required: the element values form a cycle: d.ready → d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "errors": {"if": [{"ref": "d.ready"}, {"ref": "l"}, {"ref": "l"}]}}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/errors: the element values form a cycle: d.ready → d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true, "visible": {"ref": "d.ready"}}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/visible: the element values form a cycle: d.ready → d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "visible": {"ref": "d.ready"}}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "decimals": 2, "enabled": {"ref": "d.ready"}}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "i", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}]}], "default": []}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "i", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}], "default": [{"kind": "textInput", "id": "j", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": []}], "default": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "d.ready"}, "cases": [{"when": true, "children": []}], "default": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/on: the element values form a cycle: d.ready → d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": {"if": [{"ref": "d.ready"}, "x", "y"]}, "children": []}], "default": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/cases/0/when: the element values form a cycle: d.ready → d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "d.ready"}, "cases": [{"when": true, "children": []}], "default": []}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "column", "visible": {"ref": "d.ready"}, "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/visible: the element values form a cycle: d.ready → d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "visible": {"ref": "k"}, "scope": {"state": {"z": {"init": 1}}, "checks": [{"assert": {"fn": "eq", "args": [{"ref": "z"}, 1]}, "message": "m", "targets": ["i"]}]}, "children": [{"kind": "textInput", "id": "i", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"checks": [{"assert": {"ref": "d.ready"}, "blocking": true, "message": "m", "targets": []}]}, "children": [{"kind": "textInput", "id": "i", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/scope/checks/0/assert: the element values form a cycle: d.ready → d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"checks": [{"assert": {"ref": "d.ready"}, "message": "m", "blocking": false, "targets": []}]}, "children": [{"kind": "textInput", "id": "i", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}]}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "tabs", "items": [{"id": "t", "label": "T", "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "scope": {"checks": [{"assert": {"ref": "d.ready"}, "blocking": true, "message": "m", "targets": []}]}, "children": []}], "default": []}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "/view/children/1/children/0/cases/0/scope/checks/0/assert: the element values form a cycle: d.ready → "
             "d.ready"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "scope": {"checks": [{"assert": {"ref": "d.ready"}, "blocking": false, "message": "m", "targets": []}]}, "children": []}], "default": []}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "dialog", "open": true, "title": "i", "children": [{"kind": "textInput", "id": "i", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true, "visible": {"ref": "d.ready"}}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"set": "k", "value": true}]}, {"kind": "dialog", "id": "d", "open": {"ref": "k"}, "title": "t", "children": [{"kind": "tabs", "items": [{"id": "t", "label": "T", "visible": {"ref": "d.ready"}, "children": [{"kind": "textInput", "value": {"ref": "s"}, "onChange": [{"set": "s", "value": {"ref": "event"}}], "required": true}]}]}], "actions": [{"id": "ok", "label": "ok", "enabled": {"ref": "d.ready"}, "onClick": [{"set": "k", "value": false}]}]}]})",
             "loads"},
        },
        kFlagScope);
}

// Mutation: in `rowScopesBelow`, look through no switch; the element of a row in a switch's case is not reached.
TEST_CASE("ui document near misses: what a focus command names", "[ui][document][focus]") {
    checkEach(
        {
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "textInput", "id": "x", "value": "a"}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x", "row": 3}]}, {"kind": "textInput", "id": "x", "value": "a"}]})",
             "/view/children/0/onClick/0/row: `row` names a row of a `forEach` or table; `x` is not an element of a "
             "row scope this command reaches"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}]})",
             "/view/children/0/onClick/0: `x` is not an element of this scope"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x", "row": 3}]}, {"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x", "row": 3}]}, {"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}, {"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}]})",
             "/view/children/0/onClick/0: `x` is declared in two row scopes this command reaches, at "
             "/view/children/1/children/0/id and /view/children/2/children/0/id"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x", "row": 3}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}]}], "default": []}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x", "row": 3}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}]}], "default": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}]}]})",
             "/view/children/0/onClick/0: `x` is declared in two row scopes this command reaches, at "
             "/view/children/1/default/0/children/0/id and /view/children/1/cases/0/children/0/children/0/id"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": []}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": [{"kind": "textInput", "id": "x", "value": "a"}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": []}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": []}]})",
             "/view/children/0/onClick/0: `x` is declared in the cases of two switches, at "
             "/view/children/1/cases/0/children/0/id and /view/children/2/cases/0/children/0/id; both may be mounted, "
             "so a focus cannot choose"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": []}]}], "default": []}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": []}], "default": [{"kind": "textInput", "id": "x", "value": "a"}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "y", "value": "a"}]}], "default": [{"kind": "textInput", "id": "x", "value": "a"}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x", "row": 3}]}, {"kind": "textInput", "id": "x", "value": "a"}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "textInput", "id": "x", "value": "a"}]}]}]})",
             "loads"},
            {R"({"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": [{"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "textInput", "id": "x", "value": "a"}]}]})",
             "loads"},
            {R"({"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": [{"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "textInput", "id": "x", "value": "a"}]}], "default": []}]}]})",
             "/view/default/0/children/0/onClick/0: `x` is declared in the cases of two switches, at "
             "/view/default/0/children/1/cases/0/children/0/id and /view/cases/0/children/0/id; both may be mounted, "
             "so a focus cannot choose"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x", "row": 3}]}, {"kind": "textInput", "id": "x", "value": "a"}, {"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "y", "value": "a"}]}]}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "x"}]}, {"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "textInput", "id": "x", "value": "a"}]}, {"kind": "textInput", "id": "x", "value": "a"}]})",
             "loads"},
            {R"({"kind": "column", "children": [{"kind": "button", "label": "o", "onClick": [{"focus": "n"}]}, {"kind": "textInput", "id": "x", "value": "a"}]})",
             "/view/children/0/onClick/0: `n` is not an element of this scope"},
        });
}

// Mutation: in `checkRowKeys`, leave out a column's `sortBy`; one that reads the row's own state loads.
TEST_CASE("ui document near misses: what a row's key, order and group read before the row is made",
          "[ui][document][table]") {
    checkEach({
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"pending": "q"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key: `key` is read before its row's scope exists, so it cannot read `q`, which that scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"error": "q"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key: `key` is read before its row's scope exists, so it cannot read `q`, which that scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"query": "q"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key: `key` is read before its row's scope exists, so it cannot read `q`, which that scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"errorKind": "q"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key: `key` is read before its row's scope exists, so it cannot read `q`, which that scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"refusal": "q"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key: `key` is read before its row's scope exists, so it cannot read `q`, which that scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"can": "q"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key: `key` is read before its row's scope exists, so it cannot read `q`, which that scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"map": {"ref": "l"}, "as": "n", "to": {"ref": "n"}}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"filter": {"ref": "l"}, "as": "p", "where": {"fn": "eq", "args": [{"ref": "n"}, 1]}}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key/where/args/0: `key` is read before its row's scope exists, so it cannot read `n`, which that "
         "scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"obj": {"p": {"obj": {"q": {"ref": "n"}}}}}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/key/obj/p/obj/q: `key` is read before its row's scope exists, so it cannot read `n`, which that scope "
         "declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A", "sortable": true, "sortBy": {"ref": "n"}}]})",
         "/view/columns/0/sortBy: `sortBy` is read before its row's scope exists, so it cannot read `n`, which that "
         "scope declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "columns": [{"id": "a", "label": "A", "sortable": true, "sortBy": {"row": "z"}}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "group": {"by": {"ref": "n"}, "heading": {"kind": "text", "text": "h"}}, "columns": [{"id": "a", "label": "A"}]})",
         "/view/group/by: `by` is read before its row's scope exists, so it cannot read `n`, which that scope "
         "declares"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "group": {"by": {"row": "g"}, "heading": {"kind": "text", "text": "h"}}, "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "nested": {"ref": "n"}, "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "scope": {"queries": {"q": {"model": "m", "action": "List"}}, "state": {"n": {"init": 1}}}, "nested": {"row": "kids"}, "columns": [{"id": "a", "label": "A"}]})",
         "loads"},
    });
}

// Mutation: in `checkChartAxes`, take a band that ends where it begins.
TEST_CASE("ui document near misses: a chart's axes, bands and ticks", "[ui][document][chart]") {
    checkEach({
        {R"({"kind": "chart", "summary": "s", "xScale": "log", "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/xScale: a logarithmic horizontal axis places points by `x`"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "xScale": "linear", "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "xScale": "cubic", "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/xScale: `xScale` is `linear` or `log`"},
        {R"({"kind": "chart", "summary": "s", "bands": [{"from": 1, "to": 2}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "bands": [{"from": 2, "to": 2}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/bands/0/from: a band's `from` is below its `to`"},
        {R"({"kind": "chart", "summary": "s", "bands": [{"from": {"lit": 2.5}, "to": {"lit": 1.5}}], "series": [{"points": {"lit": []}, "y": 2}]})",
         R"(/view/bands/0/from/lit: a number with a fraction is not exact; write a decimal as {"num", "den", "dp"})"},
        {R"({"kind": "chart", "summary": "s", "bands": [{"from": "a", "to": 2}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "bands": [{"from": 1, "to": "b"}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "bands": [{"from": {"ref": "n"}, "to": 2}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "bands": [{"from": 1, "to": {"ref": "n"}}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "bands": [{"from": 0, "to": 2}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/bands/0/from: a logarithmic axis holds values above 0"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "bands": [{"from": {"ref": "n"}, "to": 2}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yTicks": [{"value": 1, "label": "ok"}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yTicks": [{"value": 1, "label": 3}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yTicks": [{"value": 1, "label": {"ref": "s"}}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yTicks": [{"value": 1, "label": "mmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmm"}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/yTicks/0/label: a tick's label is at most 32 characters"},
        {R"({"kind": "chart", "summary": "s", "yTicks": [{"value": {"ref": "n"}}, {"value": {"ref": "n"}}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yTicks": [{"value": "a"}, {"value": "a"}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yTicks": [{"value": 1}, {"value": {"lit": 1.0}}], "series": [{"points": {"lit": []}, "y": 2}]})",
         R"(/view/yTicks/1/value/lit: a number with a fraction is not exact; write a decimal as {"num", "den", "dp"})"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "yTicks": [{"value": {"ref": "n"}}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "xLines": [{"value": 1}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "xScale": "log", "xLines": [{"value": 0}], "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/xScale: a logarithmic horizontal axis places points by `x`"},
        {R"({"kind": "chart", "summary": "s", "stacked": true, "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/stacked: `stacked` stacks two or more `bars` series"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "yMin": 0, "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/yMin: a logarithmic axis holds values above 0"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "yMax": -1, "series": [{"points": {"lit": []}, "y": 2}]})",
         "/view/yMax: a logarithmic axis holds values above 0"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "label": "h", "style": "histogram", "x": 1, "xTo": 2, "y": 1}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "y": 2, "label": "b", "style": "box", "low": 1, "q1": 1, "q3": 3, "high": 4}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "label": "h", "style": "histogram", "x": 1, "xTo": 2, "y": 1}, {"points": {"lit": []}, "y": 2, "label": "b", "style": "box", "low": 1, "q1": 1, "q3": 3, "high": 4}]})",
         "/view/series/1: `x` is on every series of a chart or on none"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "y": 2, "label": "b", "style": "box", "low": 1, "q1": 1, "q3": 3, "high": 4}, {"points": {"lit": []}, "label": "h", "style": "histogram", "x": 1, "xTo": 2, "y": 1}]})",
         "/view/series/1: `x` is on every series of a chart or on none"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "label": "h", "style": "histogram", "x": 1, "xTo": 2, "y": 1}, {"points": {"lit": []}, "y": 2, "label": "c", "style": "bars"}]})",
         "/view/series/1: `x` is on every series of a chart or on none"},
        {R"({"kind": "chart", "summary": "s", "series": [{"points": {"lit": []}, "y": 2, "label": "c", "style": "bars"}, {"points": {"lit": []}, "y": 2, "label": "d", "style": "bars"}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "xScale": "log", "series": [{"points": {"lit": []}, "y": 2, "x": {"row": "x"}}]})",
         "loads"},
        {R"({"kind": "chart", "summary": "s", "yScale": "log", "series": [{"points": {"lit": []}, "y": 2, "x": {"row": "x"}, "style": "bars"}]})",
         "/view/series/0/style: a `bars` series grows from 0, which a logarithmic axis does not hold"},
        {R"({"kind": "chart", "summary": "s", "stacked": true, "series": [{"points": {"lit": []}, "y": 2, "label": "c", "style": "bars"}, {"points": {"lit": []}, "y": 2, "label": "d", "style": "bars"}]})",
         "loads"},
    });
}

// Mutation: in `noteUnit`, compare no unit with the one given before; a field in two units loads.
TEST_CASE("ui document near misses: the units and members of a grid's cells", "[ui][document][table]") {
    checkEach({
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "unit": "g"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "unit": ""}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "unit": {"ref": "s"}}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "unit": 3}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "unit": "g"}, "b": {"field": "name", "unit": "g"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "unit": "g"}, "b": {"field": "name", "unit": "kg"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/b/unit: `name` is given the units `g` and `kg` by two overlays; a field "
         "is entered in one unit"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"value": 1, "unit": "g"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a/unit: `unit` is an overlay of the field a cell edits; this cell edits "
         "no field"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"text": "x"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"text": "x", "value": 1}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a: a fixed grid's cell edits its `field`, or shows its `value` or its "
         "`text`: one of them"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a: a fixed grid's cell edits its `field`, or shows its `value` or its "
         "`text`: one of them"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "one.definition"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "one.zz"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a/field: `one.zz` is not a field of the form of `Save`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "rows.a"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a/field: `rows.a` is not a field of the form of `Save`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name.a"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a/field: `name.a` is not a field of the form of `Save`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "rows": 2}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "rows": {"ref": "n"}}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a/rows: a cell's `rows` is a literal count, 1 or more"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "name", "columns": "2"}}}]}]})",
         "/view/children/1/layoutRows/0/cells/a/columns: a cell's `columns` is a literal count, 1 or more"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"forEach": "rows", "rows": [{"key": "r", "cells": {"a": {"field": "a", "unit": "g"}, "b": {"field": "a", "unit": "g"}}}]}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "layoutRows": [{"forEach": "rows", "rows": [{"key": "r", "cells": {"a": {"field": "a", "unit": "g"}, "b": {"field": "a", "unit": "kg"}}}]}]}]})",
         "/view/children/1/layoutRows/0/rows/0/cells/b/unit: `rows.a` is given the units `g` and `kg` by two "
         "overlays; a field is entered in one unit"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "rows", "selectionMode": "cells", "columns": [{"id": "a", "label": "A", "field": "a", "unit": "g"}, {"id": "b", "label": "B", "field": "a", "unit": "kg"}]}]})",
         "/view/children/1/columns/1/unit: `rows.a` is given the units `g` and `kg` by two overlays; a field is "
         "entered in one unit"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "rows", "selectionMode": "rows", "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "/view/children/1/selectionMode: a grid of a form selects cells: its `selectionMode` is `cells`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "rows", "selectionMode": {"ref": "s"}, "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "/view/children/1/selectionMode: a grid of a form selects cells: its `selectionMode` is `cells`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "rows", "selectionMode": "cells", "columns": [{"id": "a", "label": "A", "field": "a", "readonly": {"row": "x"}, "placeholder": "p", "decimals": {"row": "d"}}]}]})",
         "/view/children/1/columns/0/decimals: `row` is read only inside a forEach or table row"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "rows", "selectionMode": "cells", "columns": [{"id": "a", "label": "A", "field": "a", "decimals": 19}]}]})",
         "/view/children/1/columns/0/decimals: `decimals` is a literal integer, 0 to 18"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save"}, {"kind": "table", "form": "f", "field": "one.definition", "selectionMode": "cells", "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "/view/children/1/field: `one.definition` is not a list of records of the form of `Save`"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Plain"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "zz"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Broken"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "zz"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Save", "schema": {"ref": "s"}, "into": "vals"}, {"kind": "table", "form": "f", "columns": [{"id": "a", "label": "A"}], "layoutRows": [{"key": "r", "cells": {"a": {"field": "zz"}}}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Plain"}, {"kind": "table", "form": "f", "field": "zz", "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "loads"},
        {R"({"kind": "column", "children": [{"kind": "form", "id": "f", "model": "m", "action": "Broken"}, {"kind": "table", "form": "f", "field": "zz", "columns": [{"id": "a", "label": "A", "field": "a"}]}]})",
         "loads"},
    });
}

// Mutation: in `checkColumnPart`, take a label whose `operand` is a number.
TEST_CASE("ui document near misses: a column's display keys, summaries and groups", "[ui][document][table]") {
    checkEach({
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "readonly": true}]})",
         "/view/columns/0/readonly: `readonly` is a grid column's, read per row; this table is not a grid of a form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "options": {"ref": "l"}}]})",
         "/view/columns/0/options: `options` is a grid column's, read per row; this table is not a grid of a form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "field": {"ref": "s"}}]})",
         "/view/columns/0/field: `field` as an expression is a grid column's, read per row; this table is not a grid "
         "of a form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "unit": {"ref": "s"}}]})",
         "/view/columns/0/unit: `unit` as an expression is a grid column's, read per row; this table is not a grid of "
         "a form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "placeholder": "p"}]})",
         "/view/columns/0/placeholder: `placeholder` is a grid column's, read per row; this table is not a grid of a "
         "form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "rounding": "halfUp"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "rounding": "down"}]})",
         "/view/columns/0/rounding: `down` is not one of the values of `rounding`: halfEven or halfUp"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "date": "yyyy"}]})",
         "/view/columns/0/date: a date pattern holds yyyy, dd, and MM or MMM, each once"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "date": "qq"}]})",
         "/view/columns/0/date: a date pattern holds only yyyy, MM, MMM, dd, HH, mm, ss, xxx and the literals - / . : "
         ", and a space"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": {"lit": [{"operand": "1", "text": "one"}]}}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": {"lit": [{"operand": 1, "text": "one"}]}}]})",
         R"(/view/columns/0/labels: `labels` is a literal list of `{"operand": text, "text": text}`)"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": {"lit": [{"operand": "1", "text": 1}]}}]})",
         R"(/view/columns/0/labels: `labels` is a literal list of `{"operand": text, "text": text}`)"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": {"lit": [{"text": "one"}]}}]})",
         R"(/view/columns/0/labels: `labels` is a literal list of `{"operand": text, "text": text}`)"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": {"lit": [{"operand": "1"}]}}]})",
         R"(/view/columns/0/labels: `labels` is a literal list of `{"operand": text, "text": text}`)"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": {"ref": "l"}}]})",
         R"(/view/columns/0/labels: `labels` is a literal list of `{"operand": text, "text": text}`)"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": "a"}]})",
         R"(/view/columns/0/labels: `labels` is a literal list of `{"operand": text, "text": text}`)"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A", "labels": {"lit": []}}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "summaries": [{"key": "s", "cells": {"a": 1}}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "summaries": [{"key": "s", "cells": {"z": 1}}]})",
         "/view/summaries/0/cells/z: a summary's cells are named by the table's column ids; `z` is not one"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "summaries": [{"cells": {"a": 1}}]})",
         "/view/summaries/0: `key` is required on `summary`"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "summaries": [{"key": "s"}, {"key": "s"}]})",
         "/view/summaries/1/key: the summary `s` is declared twice"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "summaries": [{"key": "s", "position": "left"}]})",
         "/view/summaries/0/position: a summary's `position` is `bottom` or `top`"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "summaries": [{"key": "s", "position": "top"}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "groups": [{"id": "g", "label": "G", "columns": {"lit": ["a", "b"]}}]})",
         "loads"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "groups": [{"id": "g", "label": "G", "columns": {"lit": ["a", 3]}}]})",
         "/view/groups/0/columns: a group's columns are the ids of the table's column parts"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "groups": [{"id": "g", "label": "G", "columns": {"lit": ["a", "z"]}}]})",
         "/view/groups/0/columns: a group's columns are the ids of the table's column parts"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "groups": [{"id": "g", "label": "G", "columns": {"lit": ["a"]}}]})",
         "/view/groups/0/columns: a group has 2 to 16 columns"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "groups": [{"id": "g", "label": "G", "columns": {"ref": "l"}}]})",
         "/view/groups/0/columns: a group's `columns` is a literal list of its columns' ids"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "groups": [{"id": "g", "label": "G"}]})",
         "/view/groups/0: `columns` is required on `columnGroup`"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "highlightKey": 3})",
         "/view/highlightKey: `highlightKey` links a model-backed table to a chart"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "filters": {"columns": {}}})",
         "/view/filters: `filters` belongs to a model-backed table; filter `rows` with `filter`"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "filters": {}})",
         R"(/view/filters: an empty object is not an expression; a constant record is {"lit": {}})"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "filters": {"ref": "s"}})",
         "/view/filters: `filters` belongs to a model-backed table; filter `rows` with `filter`"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "filters": {"columns": {}, "more": {}}})",
         "/view/filters: `columns` is not an expression form of expr/1"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "filters": {"groups": 3}})",
         R"(/view/filters: `filters` is not a filter: 1:11: expected_bracket
   {"groups":3}
             ^)"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "appendRows": true})",
         "/view/appendRows: `appendRows` is a grid's; this table is not a grid of a form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "rowsFixed": false})",
         "/view/rowsFixed: `rowsFixed` is a grid's; this table is not a grid of a form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": [{"id": "a", "label": "A"}, {"id": "b", "label": "B"}], "selectionMode": "cells"})",
         "/view/selectionMode: `selectionMode` `cells` is a grid's; this table is not a grid of a form"},
        {R"({"kind": "table", "rows": {"ref": "l"}, "key": {"row": "id"}, "columns": {"ref": "l"}, "summaries": [{"key": "s", "cells": {"z": 1}}]})",
         "loads"},
    });
}

// Mutation: in `checkReadOnlyContent`, leave out what its parts hold; a button in a switch case of an entry loads.
TEST_CASE("ui document near misses: content, tools, menus and grids", "[ui][document]") {
    checkEach(
        {
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "text", "text": "a"}]})",
             "loads"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "text", "text": "a", "autofocus": true}]})",
             "/view/children/0/autofocus: an entry's content is read-only; put the control beside the entry"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "text", "text": "a", "keys": {"Enter": [{"set": "n", "value": 1}]}}]})",
             "/view/children/0/keys: an entry's content is read-only; put the control beside the entry"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "text", "text": "a", "drag": {"payload": 1}}]})",
             "/view/children/0/drag: an entry's content is read-only; put the control beside the entry"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "text", "text": "a", "drop": {"onDrop": [{"set": "n", "value": 1}]}}]})",
             "/view/children/0/drop: an entry's content is read-only; put the control beside the entry"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "button", "label": "a"}]})",
             "/view/children/0: an entry's content is read-only; put the control beside the entry"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "row", "children": [{"kind": "button", "label": "a"}]}]})",
             "/view/children/0/children/0: an entry's content is read-only; put the control beside the entry"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "button", "label": "a"}]}], "default": []}]})",
             "/view/children/0/cases/0/children/0: an entry's content is read-only; put the control beside the entry"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": [{"kind": "switch", "on": {"ref": "s"}, "cases": [{"when": "x", "children": [{"kind": "text", "text": "a"}]}], "default": []}]})",
             "loads"},
            {R"({"kind": "button", "style": "item", "onClick": [{"set": "n", "value": 1}], "children": []})", "loads"},
            {R"({"kind": "button", "label": "a", "children": [{"kind": "text", "text": "a"}]})",
             "/view/children: only a list entry holds content; a push button has a label"},
            {R"({"kind": "button", "label": "a", "children": []})", "loads"},
            {R"({"kind": "button", "style": "item", "label": "a"})", "loads"},
            {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true}]})", "loads"},
            {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "keys": "Ctrl+A"}]})",
             "/view/items/0: a separator is a line between entries and takes no other key"},
            {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "onClick": [{"set": "n", "value": 1}]}]})",
             "/view/items/0: a separator is a line between entries and takes no other key"},
            {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "enabled": true}]})",
             "/view/items/0: a separator is a line between entries and takes no other key"},
            {R"({"kind": "menu", "label": "m", "style": "button", "items": [{"separator": true, "items": [{"label": "a", "onClick": [{"set": "n", "value": 1}]}]}]})",
             "/view/items/0: a separator is a line between entries and takes no other key"},
            {R"({"kind": "grid", "columns": 2, "minColumnWidth": 20, "children": []})", "loads"},
            {R"({"kind": "grid", "columns": 1, "minColumnWidth": 20, "children": []})",
             "/view/minColumnWidth: `minColumnWidth` has nothing to drop from one column"},
            {R"({"kind": "grid", "columns": {"ref": "n"}, "minColumnWidth": 20, "children": []})", "loads"},
            {R"({"kind": "grid", "columns": "2", "minColumnWidth": 20, "children": []})", "loads"},
            {R"({"kind": "grid", "minColumnWidth": 20, "children": []})",
             "/view/minColumnWidth: `minColumnWidth` needs `columns`: it drops columns from that count as the grid "
             "narrows"},
            {R"({"kind": "grid", "tracks": [{"width": {"lit": {"fixed": 3}}}], "minColumnWidth": 20, "children": []})",
             "/view/minColumnWidth: a grid with tracks sizes its own columns; `minColumnWidth` is for equal columns"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": "horizontal", "wrap": true, "children": [{"kind": "text", "text": "a"}]})",
             "loads"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": "vertical", "wrap": true, "children": [{"kind": "text", "text": "a"}]})",
             R"(/view/wrap: `wrap` fills lines along a row; this `forEach`'s `axis` is not "horizontal")"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": "horizontal", "divided": true, "children": [{"kind": "text", "text": "a"}]})",
             R"(/view/divided: `divided` draws rules between rows of a column; this `forEach`'s `axis` is "horizontal")"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": "vertical", "divided": true, "children": [{"kind": "text", "text": "a"}]})",
             "loads"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": 3, "wrap": true, "children": [{"kind": "text", "text": "a"}]})",
             R"(/view/wrap: `wrap` fills lines along a row; this `forEach`'s `axis` is not "horizontal")"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": {"ref": "s"}, "wrap": true, "divided": true, "children": [{"kind": "text", "text": "a"}]})",
             "loads"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": "horizontal", "children": [{"kind": "text", "text": "a", "sizing": {"lit": {"width": {"percent": 50}}}}]})",
             "loads"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": {"ref": "s"}, "children": [{"kind": "text", "text": "a", "sizing": {"lit": {"width": {"percent": 50}}}}]})",
             "/view/children/0/sizing: `percent` sizes a width along a row or a horizontal splitter; nothing here "
             "takes a share"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "children": [{"kind": "text", "text": "a", "sizing": {"lit": {"width": {"percent": 50}}}}]})",
             "/view/children/0/sizing: `percent` sizes a width along a row or a horizontal splitter; nothing here "
             "takes a share"},
            {R"({"kind": "forEach", "rows": {"ref": "l"}, "key": {"row": "id"}, "axis": "horizontal", "wrap": true, "children": [{"kind": "text", "text": "a", "sizing": {"lit": {"width": {"percent": 50}}}}]})",
             "/view/children/0/sizing: `percent` sizes a width along a row or a horizontal splitter; nothing here "
             "takes a share"},
            {R"({"kind": "text", "spans": {"list": [{"obj": {"text": "a", "strong": 1}}]}})",
             "/view/spans/list/0/obj/strong: a run's `strong` is true or false"},
            {R"({"kind": "text", "spans": {"list": [{"obj": {"text": "a", "tone": "zz"}}]}})",
             "/view/spans/list/0/obj/tone: a run's `tone` is neutral, info, ok, warn or err"},
            {R"({"kind": "text", "spans": {"list": [{"obj": {"text": "a", "action": {"ref": "k"}}}]}})", "loads"},
            {R"({"kind": "text", "spans": {"list": [{"obj": {"strong": true}}]}})",
             "/view/spans/list/0: a run's record gives its `text`"},
            {R"({"kind": "text", "spans": {"list": [{"obj": {"text": "a", "size": 1}}]}})",
             "/view/spans/list/0/obj/size: a run takes `text`, `strong`, `mono` and `tone`, not `size`"},
            {R"({"kind": "text", "spans": {"lit": [{"text": "a", "tone": 3}]}})",
             "/view/spans: a run's `tone` is neutral, info, ok, warn or err"},
            {R"({"kind": "text", "spans": {"lit": [{"text": "a", "strong": "x"}]}})",
             "/view/spans: a run's `strong` is true or false"},
            {R"({"kind": "text", "spans": {"lit": [{"strong": true}]}})",
             "/view/spans: a run's record gives its `text`"},
            {R"({"kind": "text", "spans": {"lit": [{"text": "a", "size": 2}]}})",
             "/view/spans: a run takes `text`, `strong`, `mono` and `tone`, not `size`"},
            {R"({"kind": "text", "spans": {"lit": [3]}})", "/view/spans: a run is a string or a record with `text`"},
            {R"({"kind": "select", "options": {"ref": "l"}, "selected": {"ref": "s"}, "style": "radio"})", "loads"},
            {R"({"kind": "select", "options": {"ref": "l"}, "selected": {"ref": "s"}, "style": "zz"})",
             "/view/style: `zz` is not one of the values of `style`"},
            {R"({"kind": "select", "options": {"ref": "l"}, "selected": {"ref": "s"}, "style": 3})",
             "/view/style: `style` is a name"},
            {R"({"kind": "select", "options": {"ref": "l"}, "selected": {"ref": "s"}, "style": {"ref": "s"}})",
             "loads"},
            {R"({"kind": "dateTimeInput", "value": {"ref": "s"}})", "loads"},
            {R"({"kind": "dateTimeInput", "value": {"ref": "n"}})",
             "/view/value: `dateTimeInput` shows a timestamp or an ISO-8601 date or date-time string; `value` is int"},
            {R"({"kind": "dateTimeInput", "value": {"ref": "k"}})",
             "/view/value: `dateTimeInput` shows a timestamp or an ISO-8601 date or date-time string; `value` is "
             "bool"},
            {R"({"kind": "dateTimeInput", "value": {"ref": "l"}})",
             "/view/value: `dateTimeInput` shows a timestamp or an ISO-8601 date or date-time string; `value` is "
             "list<any>"},
        },
        kFlagScope);
}

// Mutation: in `valueReads`, follow no `let`; the text that shows itself through one loads.
TEST_CASE("ui document near misses: a name that stands for another, and what it stands for", "[ui][document]") {
    checkEach({{R"({"kind": "text", "id": "b", "text": "x", "visible": {"ref": "e"}, "enabled": {"ref": "e"}})",
                "/view/visible: the element values form a cycle: b.visible → b.visible"}},
              R"("state": {"k": {"init": true}}, "let": {"e": {"ref": "b.visible"}},)");
    checkEach(
        {{R"({"kind": "text", "id": "b", "text": "x", "visible": {"ref": "e"}, "enabled": {"ref": "e"}})", "loads"}},
        R"("state": {"k": {"init": true}}, "let": {"e": {"ref": "k"}},)");
    checkEach(
        {{R"({"kind": "text", "id": "b", "text": "x", "visible": {"ref": "e"}, "enabled": {"ref": "e"}})", "loads"}},
        R"("state": {"k": {"init": true}}, "let": {"e": {"ref": "k"}, "g": {"ref": "e"}},)");
    checkEach({{R"({"kind": "text", "id": "b", "text": "x", "visible": {"ref": "e"}, "enabled": {"ref": "e"}})",
                "/state/e/init: the element values form a cycle: b.visible → e → b.visible"}},
              R"("state": {"e": {"init": {"ref": "b.visible"}}},)");
    checkEach(
        {{R"({"kind": "text", "id": "b", "text": "x", "visible": {"ref": "e"}, "enabled": {"ref": "e"}})", "loads"}},
        R"("state": {"k": {"init": true}, "e": {"init": {"ref": "k"}}},)");
    checkEach({{R"({"kind": "text", "id": "b", "text": "x", "visible": {"ref": "e"}, "enabled": {"ref": "e"}})",
                "/view/enabled: the element values form a cycle: b.enabled → b.enabled"}},
              R"("state": {"k": {"init": true}}, "let": {"e": {"if": [{"ref": "k"}, {"ref": "b.enabled"}, true]}},)");
}

// Mutation: in `readQuery`, follow no `let`; the watch of one has no warning.
TEST_CASE("ui document near misses: what a watch and a mutation do to a query", "[ui][document]") {
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"query": "q"}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"ref": "q"}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"ref": "n"}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"query": "q"}, "do": [{"set": "n", "value": 1}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"query": "q"}, "do": [{"if": [{"fn": "eq", "args": [{"ref": "n"}, 1]}, [{"set": "n", "value": 1}], [{"run": "save"}]]}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"query": "q"}, "do": [{"if": [{"fn": "eq", "args": [{"ref": "n"}, 1]}, [{"run": "save"}]]}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"query": "q"}, "do": [{"run": "save"}], "source": "user"}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"obj": {"a": 1, "b": {"query": "q"}}}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"obj": {"a": 1, "b": {"ref": "n"}}}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"map": {"ref": "l"}, "as": "q", "to": {"ref": "q"}}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"map": {"query": "q"}, "as": "i", "to": {"ref": "i"}}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"map": {"ref": "l"}, "as": "i", "to": {"query": "q"}}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(loads; warns /watch/0: the watch reads the query `q` and runs `save`, which changes data: another client's change refetches the query and runs it again; give the watch "source": "user")"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save"}}, "let": {"e": {"query": "q"}}, "watch": [{"on": {"ref": "e"}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save"}}, "let": {"e": {"ref": "n"}}, "watch": [{"on": {"obj": {"a": {"ref": "e"}, "b": {"ref": "e"}}}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save"}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"refetch": "q"}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"set": "n", "value": 1}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"if": [{"fn": "eq", "args": [{"ref": "n"}, 1]}, [{"refetch": "q"}]]}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "onSuccess": [{"if": [{"fn": "eq", "args": [{"ref": "n"}, 1]}, [{"set": "n", "value": 1}], [{"refetch": "q"}]]}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          "/mutations/save/optimistic: `List` answers a record, so a patch of `q` names the member holding its list "
          "with `at`"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "optimistic": {"query": "q", "key": 1, "with": {"obj": {"name": "a"}}}}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          "/mutations/save/optimistic: `List` answers a record, so a patch of `q` names the member holding its list "
          "with `at`"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "optimistic": {"query": "q", "key": 1, "with": {"obj": {"total": 1}}}}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "optimistic": {"query": "q", "at": "items", "key": 1, "with": {"obj": {"name": "a"}}}}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          "/mutations/save/optimistic/at: the result of `List` has no list member `zz`"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "optimistic": {"query": "q", "at": "zz", "key": 1, "with": {"ref": "n"}}}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          "/mutations/save/optimistic/at: `at` names the member of the query's record that holds the list"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "optimistic": {"query": "q", "at": "", "key": 1, "with": {"obj": {}}}}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(/mutations/save/optimistic: an optimistic write is {"query": q, "at"?: m, "key": e, "with": e})"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "optimistic": {"query": "q", "key": 1}}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          R"(/mutations/save/optimistic: an optimistic write is {"query": q, "at"?: m, "key": e, "with": e})"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Save", "optimistic": {"query": "q", "with": 1}}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          "loads; warns /mutations/save: nothing refreshes after `save` succeeds: `Plain` declares no effects, and no "
          "`refetch` follows it; declare what it changes, or `effects::none` when it changes nothing"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Plain"}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Plain", "onSuccess": [{"refetch": "q"}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})",
          "loads; warns /mutations/save: nothing refreshes after `save` succeeds: `Plain` declares no effects, and no "
          "`refetch` follows it; declare what it changes, or `effects::none` when it changes nothing"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Plain", "onSuccess": [{"set": "n", "value": 1}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Plain", "onSuccess": [{"if": [{"fn": "eq", "args": [{"ref": "n"}, 1]}, [{"refetch": "q"}]]}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Plain", "onSuccess": [{"if": [{"fn": "eq", "args": [{"ref": "n"}, 1]}, [{"set": "n", "value": 1}], [{"refetch": "q"}]]}]}},)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Plain", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"query": "q"}, "do": [{"run": "save"}]}],)");
    checkEach(
        {{R"({"kind": "text", "text": "a"})", "loads"}},
        R"("models": {"m": {"type": "M"}}, "state": {"n": {"init": 1}, "l": {"init": {"lit": []}}}, "queries": {"q": {"model": "m", "action": "List"}}, "mutations": {"save": {"model": "m", "action": "Plain", "onSuccess": [{"refetch": "q"}]}}, "watch": [{"on": {"ref": "q"}, "do": [{"run": "save"}]}],)");
}

// NOLINTEND(modernize-use-designated-initializers)
