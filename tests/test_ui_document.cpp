// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <morph/ui/detail/chord.hpp>
#include <morph/ui/document.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/chord_cases.hpp"
#include "ui_corpus.hpp"

using morph::ui::ActionInfo;
using morph::ui::CommandKind;
using morph::ui::Concurrency;
using morph::ui::Document;
using morph::ui::InstanceMode;
using morph::ui::Json;
using morph::ui::loadDocument;
using morph::ui::loadDocumentText;
using morph::ui::LoadOptions;
using morph::ui::ModelInfo;
using morph::ui::WatchSource;
using morph::ui::testing::member;
using morph::ui::testing::optionalMember;

namespace {

Json const& documentsCorpus() {
    static Json const corpus = morph::ui::testing::loadCorpus(MORPH_UI_DOCUMENTS_CORPUS);
    return corpus;
}

std::vector<std::string> stringsOf(Json const* json) {
    std::vector<std::string> out;
    if (json != nullptr) {
        for (Json const& entry : std::get<Json::array_t>(json->data)) {
            out.push_back(std::get<std::string>(entry.data));
        }
    }
    return out;
}

/// The corpus catalog, answered through the two lookups a client or a server supplies.
LoadOptions catalogOptions() {
    Json const& catalog = member(documentsCorpus(), "catalog");
    Json const& models = member(catalog, "models");
    Json const& actions = member(catalog, "actions");
    LoadOptions options;
    options.catalog.model = [&models](std::string_view type) -> std::optional<ModelInfo> {
        Json const* const entry = optionalMember(models, type);
        if (entry == nullptr) {
            return std::nullopt;
        }
        ModelInfo info;
        info.keyed = optionalMember(*entry, "keyed") != nullptr;
        info.stateless = optionalMember(*entry, "stateless") != nullptr;
        return info;
    };
    options.catalog.action = [&actions](std::string_view action) -> std::optional<ActionInfo> {
        Json const* const entry = optionalMember(actions, action);
        if (entry == nullptr) {
            return std::nullopt;
        }
        ActionInfo info;
        info.modelType = std::get<std::string>(member(*entry, "model").data);
        info.calculatedFields = stringsOf(optionalMember(*entry, "calculated"));
        info.secretFields = stringsOf(optionalMember(*entry, "secret"));
        info.credential = optionalMember(*entry, "credential") != nullptr;
        if (Json const* const lists = optionalMember(*entry, "lists")) {
            info.listFields = stringsOf(lists);
        }
        return info;
    };
    return options;
}

/// A case's document: given whole (`raw`), or the corpus base with the case's keys laid over it and `omit` removed.
Json caseDocument(Json const& entry) {
    if (Json const* const raw = optionalMember(entry, "raw")) {
        return *raw;
    }
    Json doc = member(documentsCorpus(), "base");
    auto& fields = std::get<Json::object_t>(doc.data);
    if (Json const* const overlay = optionalMember(entry, "doc")) {
        for (auto const& [key, value] : std::get<Json::object_t>(overlay->data)) {
            fields[key] = value;
        }
    }
    for (std::string const& key : stringsOf(optionalMember(entry, "omit"))) {
        fields.erase(key);
    }
    return doc;
}

}  // namespace

// Mutation: drop the row-scope `instance` rule -> "a row model alias without an instance" is accepted.
// Mutation: skip the let cycle check (derivedType returns `any` while visiting) -> "a let cycle" is accepted.
TEST_CASE("ui document: the invalid corpus is refused with its path and reason", "[ui][document]") {
    LoadOptions const options = catalogOptions();
    std::size_t refused = 0;
    for (Json const& entry : std::get<Json::array_t>(member(documentsCorpus(), "invalid").data)) {
        std::string const name = std::get<std::string>(member(entry, "name").data);
        CAPTURE(name);
        Json const doc = caseDocument(entry);
        bool const needsCatalog = optionalMember(entry, "catalog") != nullptr;
        auto const loaded = needsCatalog ? loadDocument(doc, options) : loadDocument(doc);
        REQUIRE_FALSE(loaded.has_value());
        CAPTURE(loaded.error().message());
        CHECK(loaded.error().path == std::get<std::string>(member(entry, "at").data));
        CHECK(loaded.error().reason.contains(std::get<std::string>(member(entry, "reason").data)));
        if (needsCatalog) {
            // The catalog rules are the only ones these documents break.
            auto const withoutCatalog = loadDocument(doc);
            if (!withoutCatalog) {
                FAIL("refused without a catalog: " << withoutCatalog.error().message());
            }
        }
        ++refused;
    }
    CHECK(refused > 200);
}

// Mutation: make loadDocument refuse every `custom` node -> the reference screen is refused.
TEST_CASE("ui document: the valid corpus loads, with and without the catalog", "[ui][document]") {
    LoadOptions const options = catalogOptions();
    for (Json const& entry : std::get<Json::array_t>(member(documentsCorpus(), "valid").data)) {
        std::string const name = std::get<std::string>(member(entry, "name").data);
        CAPTURE(name);
        Json const& doc = member(entry, "doc");
        bool const catalogToo = optionalMember(entry, "noCatalog") == nullptr;
        for (bool const withCatalog : {false, catalogToo}) {
            auto const loaded = withCatalog ? loadDocument(doc, options) : loadDocument(doc);
            if (!loaded) {
                FAIL("refused: " << loaded.error().message());
            }
        }
    }
}

// Mutation: store the params in a map rather than in declaration order -> the params order check fails.
TEST_CASE("ui document: the model holds what the document declares", "[ui][document]") {
    Json const& entry = std::get<Json::array_t>(member(documentsCorpus(), "valid").data).front();
    auto const loaded = loadDocument(member(entry, "doc"), catalogOptions());
    REQUIRE(loaded.has_value());
    Document const& doc = *loaded;
    CHECK(doc.vocab == "ui/1");
    CHECK(doc.id == "lims.results");
    REQUIRE(doc.params.size() == 2);
    CHECK(doc.params.at(0).first == "sampleId");
    CHECK(doc.params.at(0).second.name() == "int");
    CHECK(doc.params.at(1).second.name() == "string?");
    CHECK(doc.title != nullptr);
    CHECK(doc.identity != nullptr);
    CHECK(doc.dirty != nullptr);
    CHECK(doc.showErrors == "touched");
    CHECK(doc.lifecycle.size() == 4);
    CHECK(doc.keys.size() == 9);
    CHECK(doc.prefetch == std::vector<std::string>{"results", "prefetchable"});

    REQUIRE(doc.scope.models.size() == 6);
    CHECK(doc.scope.models.at(5).instance == InstanceMode::Keyed);
    CHECK(doc.scope.models.at(0).instance == InstanceMode::Keyed);
    CHECK(doc.scope.models.at(0).key != nullptr);
    CHECK(doc.scope.models.at(1).instance == InstanceMode::Default);
    CHECK(doc.scope.models.at(2).instance == InstanceMode::Shared);
    CHECK(doc.scope.models.at(3).instance == InstanceMode::Private);
    CHECK(doc.scope.models.at(4).instance == InstanceMode::Borrowed);
    CHECK(doc.scope.models.at(4).borrowedFrom == "sample");

    REQUIRE(doc.scope.queries.size() == 4);
    auto const& results = doc.scope.queries.at(0);
    CHECK(results.name == "results");
    CHECK(results.staleTime == 1000);
    CHECK_FALSE(results.evaluate);
    CHECK(doc.scope.queries.at(2).evaluate);

    REQUIRE(doc.scope.mutations.size() == 4);
    auto const& capture = doc.scope.mutations.at(0);
    CHECK(capture.concurrency == Concurrency::Serial);
    CHECK(capture.serialKey != nullptr);
    CHECK(capture.offlineQueue);
    CHECK(capture.optimistic.has_value());
    CHECK(capture.onSuccess.size() == 1);
    CHECK(capture.onSuccess.front().kind == CommandKind::Set);
    CHECK(doc.scope.mutations.at(1).concurrency == Concurrency::Exclusive);
    CHECK(doc.scope.mutations.at(2).concurrency == Concurrency::Latest);
    CHECK(doc.scope.mutations.at(3).concurrency == Concurrency::Parallel);

    REQUIRE(doc.scope.watches.size() == 3);
    CHECK(doc.scope.watches.at(0).source == WatchSource::User);
    CHECK(doc.scope.watches.at(1).source == WatchSource::Any);
    REQUIRE(doc.scope.checks.size() == 1);
    CHECK(doc.scope.checks.front().blocking);
    CHECK(doc.scope.checks.front().targets == std::vector<std::string>{"dilution"});

    REQUIRE(doc.components.size() == 2);
    auto const& chart = doc.components.at("ConcentrationChart");
    CHECK(chart.props.at("limit") == "exact");
    CHECK(chart.events.at("pointSelected").name() == "key");
    CHECK(chart.fallback != nullptr);
    CHECK(doc.components.at("ResultGrid").version == 2);
    CHECK(doc.customize.at("density").options.size() == 2);
    CHECK(doc.customize.at("density").defaultValue == morph::ui::Value{"comfortable"});
    CHECK(doc.customize.at("resultFilter").type.name() == "string?");

    REQUIRE(doc.view != nullptr);
    CHECK(doc.view->kind == "column");
    CHECK(doc.view->prop("gap") != nullptr);
    CHECK(doc.view->prop("nope") == nullptr);
    CHECK(doc.view->event("nope") == nullptr);
    CHECK(doc.view->nodes("nope").empty());
    CHECK(doc.view->partList("nope").empty());
    CHECK(doc.view->name("nope").empty());
    auto const children = doc.view->nodes("children");
    REQUIRE(children.size() > 10);
    auto const& heading = *children.front();
    CHECK(heading.id == "heading");
    CHECK(heading.name("testId") == "heading");
    REQUIRE(heading.partList("a11y").size() == 1);
    CHECK(heading.partList("a11y").front()->name("role") == "heading");
    auto const& button = *children[4];
    REQUIRE(button.event("onClick") != nullptr);
    CHECK(button.event("onClick")->front().kind == CommandKind::Seq);
    CHECK(button.event("onClick")->front().commands.size() == 3);
}

// Mutation: leave the document id out of the refusal -> the message check fails.
TEST_CASE("ui document: a refusal names the document", "[ui][document]") {
    auto const refused = loadDocumentText(R"({"vocab": "ui/1", "id": "lims.results", "view": {"kind": "nope"}})");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().document == "lims.results");
    CHECK(refused.error().message() == "document lims.results at /view/kind: the node kind `nope` is not in ui/1");

    auto const notJson = loadDocumentText("{");
    REQUIRE_FALSE(notJson.has_value());
    CHECK(notJson.error().reason.starts_with("not JSON"));

    auto const noId = loadDocumentText(R"({"vocab": "ui/1", "id": 5})");
    REQUIRE_FALSE(noId.has_value());
    CHECK(noId.error().document.empty());
    CHECK(noId.error().path == "/id");

    auto const loaded = loadDocumentText(R"({"vocab": "ui/1", "id": "t", "view": {"kind": "text", "text": "x"}})");
    REQUIRE(loaded.has_value());
    CHECK(loaded->view->kind == "text");

    auto const kinds = morph::ui::nodeKinds();
    CHECK(kinds.size() == 47);
    CHECK(std::ranges::find(kinds, "place") != kinds.end());
    CHECK(std::ranges::find(kinds, "page") != kinds.end());
    CHECK(std::ranges::find(kinds, "pageRegion") != kinds.end());
    CHECK(std::ranges::find(kinds, "localeScope") != kinds.end());
    CHECK(std::ranges::find(kinds, "actionBar") != kinds.end());
    CHECK(std::ranges::find(kinds, "chart") != kinds.end());
    CHECK(std::ranges::find(kinds, "dateTimeInput") != kinds.end());
    CHECK(std::ranges::find(kinds, "colorInput") != kinds.end());
    CHECK(std::ranges::find(kinds, "image") != kinds.end());
    CHECK(std::ranges::find(kinds, "menuItem") == kinds.end());
}

// Mutation: drop a refusal of `checkMinColumnWidth` (the grid loads and the key does nothing), or accept a computed
// value (the mount would read a number it cannot know at load).
TEST_CASE("ui document: a grid's least column width is a literal 1 to 64 for a grid of several columns without tracks",
          "[ui][document]") {
    auto const grid = [](std::string const& keys) {
        return loadDocumentText(R"({"vocab": "ui/1", "id": "g", "view": {"kind": "grid", )" + keys +
                                R"("children": []}})");
    };
    CHECK(grid(R"("columns": 3, "minColumnWidth": 25,)").has_value());
    CHECK(grid(R"("columns": 3, "minColumnWidth": 1,)").has_value());
    CHECK(grid(R"("columns": 3, "minColumnWidth": 64,)").has_value());
    // A computed column count is not known at load, so it is not judged.
    CHECK(grid(R"("columns": {"env": "widthClass"}, "minColumnWidth": 25,)").has_value());
    for (char const* const refused :
         {R"("columns": 3, "minColumnWidth": 0,)", R"("columns": 3, "minColumnWidth": 65,)",
          R"("columns": 3, "minColumnWidth": {"env": "widthClass"},)", R"("minColumnWidth": 25,)",
          R"("columns": 1, "minColumnWidth": 25,)", R"("tracks": [{}, {}], "minColumnWidth": 25,)"}) {
        INFO(refused);
        auto const loaded = grid(refused);
        REQUIRE_FALSE(loaded.has_value());
        CHECK(loaded.error().path.starts_with("/view/minColumnWidth"));
    }
}

// Mutation: drop `actionBar` from `kKinds` (it is refused as an unknown kind), give it `gap` (the theme's gap is then
// overridden by a literal), or refuse `wrap` again.
TEST_CASE("ui document: an action bar takes children, align, justify and wrap, and no gap", "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "a", "view": {"kind": "actionBar", "align": "center",
        "justify": "end", "wrap": true, "children": [{"kind": "button", "label": "a"}, {"kind": "button", "label": "b"}]}})")
              .has_value());
    auto const refused =
        loadDocumentText(R"({"vocab": "ui/1", "id": "a", "view": {"kind": "actionBar", "gap": 1, "children": []}})");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().path == "/view/gap");
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "a", "view": {"kind": "actionBar", "wrap": false,
        "children": []}})")
              .has_value());
    auto const badJustify = loadDocumentText(
        R"({"vocab": "ui/1", "id": "a", "view": {"kind": "actionBar", "justify": "sideways", "children": []}})");
    CHECK_FALSE(badJustify.has_value());
}

TEST_CASE("ui document: a button's emphasis is normal, primary, danger or ghost", "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "column", "children": [
        {"kind": "button", "label": "a", "emphasis": "primary"},
        {"kind": "button", "label": "b", "emphasis": "danger"},
        {"kind": "button", "label": "c", "emphasis": "normal"},
        {"kind": "button", "label": "d", "emphasis": "ghost"}]}})")
              .has_value());
    auto const refused = loadDocumentText(
        R"({"vocab": "ui/1", "id": "e", "view": {"kind": "button", "label": "a", "emphasis": "loud"}})");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message() == "document e at /view/emphasis: `loud` is not one of the values of `emphasis`");
}

TEST_CASE("ui document: a dialog or drawer's literal sizing accepts fixed but refuses stretch", "[ui][document]") {
    CHECK(loadDocumentText(
              R"({"vocab": "ui/1", "id": "e", "view": {"kind": "dialog", "sizing": {"lit": {"fixed": 80}}}})")
              .has_value());
    auto const stretchingWidth = loadDocumentText(
        R"({"vocab": "ui/1", "id": "e", "view": {"kind": "dialog", "sizing": {"lit": {"stretch": 1}}}})");
    REQUIRE_FALSE(stretchingWidth.has_value());
    CHECK(stretchingWidth.error().message().contains("an overlay is sized by the frontend"));
    auto const stretchingHeight = loadDocumentText(
        R"({"vocab": "ui/1", "id": "e", "view": {"kind": "drawer",
            "sizing": {"lit": {"width": "content", "height": {"stretch": 1}}}}})");
    REQUIRE_FALSE(stretchingHeight.has_value());
    CHECK(stretchingHeight.error().message().contains("an overlay is sized by the frontend"));
}

// A date input shows a timestamp or an ISO-8601 date or date-time string; any other type it can never show.
// Mutation: drop the refusal in checkDateValue (the int case loads).
TEST_CASE("ui document: a date input's value is a timestamp or a string, and any other type is refused",
          "[ui][document]") {
    auto const refused = loadDocumentText(R"({"vocab": "ui/1", "id": "d",
        "state": { "n": { "init": 1 } },
        "view": { "kind": "dateTimeInput", "value": { "ref": "n" } }})");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().path == "/view/value");
    CHECK(refused.error().reason ==
          "`dateTimeInput` shows a timestamp or an ISO-8601 date or date-time string; `value` is int");

    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "d",
        "state": { "when": { "type": "string" } },
        "view": { "kind": "dateTimeInput", "value": { "ref": "when" } }})")
              .has_value());
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "d",
        "state": { "when": { "type": "timestamp" } },
        "view": { "kind": "dateTimeInput", "value": { "ref": "when" } }})")
              .has_value());
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "d",
        "state": { "when": { "type": "any" } },
        "view": { "kind": "dateTimeInput", "value": { "ref": "when" } }})")
              .has_value());
}

// Mutation: drop `spans` from the text's keys, and the first two documents are refused; drop the run check, and the
// third loads.
TEST_CASE("ui document: a text's spans load beside or in place of its text, and a run without text is refused",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "text",
        "spans": {"list": ["Lot ", {"obj": {"text": "L-26-0381", "mono": true}}]}}})")
              .has_value());
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "banner", "text": "Lot L-26-0381",
        "spans": {"list": ["Lot ", {"obj": {"text": "L-26-0381", "mono": true, "strong": false}}]}}})")
              .has_value());
    auto const noText = loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "text",
        "spans": {"list": ["Lot ", {"obj": {"strong": true}}]}}})");
    REQUIRE_FALSE(noText.has_value());
    CHECK(noText.error().path == "/view/spans/list/1");
    CHECK(noText.error().reason == "a run's record gives its `text`");
    auto const notAFlag = loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "text",
        "spans": {"list": [{"obj": {"text": "x", "mono": "yes"}}]}}})");
    REQUIRE_FALSE(notAFlag.has_value());
    CHECK(notAFlag.error().reason == "a run's `mono` is true or false");
    auto const number = loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "text",
        "spans": {"list": [7]}}})");
    REQUIRE_FALSE(number.has_value());
    CHECK(number.error().reason == "a run is a string or a record with `text`");
}

// Mutation: drop checkCaptionWidth (a computed, zero, oversized or caption-less width loads).
TEST_CASE("ui document: a captionWidth is a literal integer, 1 to 64, and needs inline captions", "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "k", "view": {"kind": "keyValue", "captionWidth": 12,
        "items": {"list": []}}})")
              .has_value());
    for (std::string const width : {"1.5", "0", "65", R"({"ref": "w"})"}) {
        auto const refused = loadDocumentText(R"({"vocab": "ui/1", "id": "k", "state": {"w": {"init": 12}},
            "view": {"kind": "keyValue", "captionWidth": )" +
                                              width + R"(, "items": {"list": []}}})");
        INFO(width);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().path == "/view/captionWidth");
    }
    auto const stacked = loadDocumentText(R"({"vocab": "ui/1", "id": "k", "view": {"kind": "keyValue",
        "fieldLayout": "stacked", "captionWidth": 12, "items": {"list": []}}})");
    REQUIRE_FALSE(stacked.has_value());
    CHECK(stacked.error().reason == "`captionWidth` needs inline captions");
    auto const form = loadDocumentText(R"({"vocab": "ui/1", "id": "f", "models": {"m": {"type": "Lims_SampleModel"}},
        "view": {"kind": "collection", "model": "m", "action": "Lims_Add", "captionWidth": 12}})");
    REQUIRE_FALSE(form.has_value());
    CHECK(form.error().reason == "`captionWidth` needs inline captions");
}

// Mutation: leave "caption" out of the loader's role list (the document is refused).
TEST_CASE("ui document: a text's role may be caption, and an unknown role is still refused", "[ui][document]") {
    CHECK(loadDocumentText(
              R"({"vocab": "ui/1", "id": "r", "view": {"kind": "text", "text": "Note", "role": "caption"}})")
              .has_value());
    auto const refused = loadDocumentText(
        R"({"vocab": "ui/1", "id": "r", "view": {"kind": "text", "text": "Note", "role": "captions"}})");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().path == "/view/role");
}

// Mutation: leave "label" out of the loader's role list (the document is refused).
TEST_CASE("ui document: a text's role may be label", "[ui][document]") {
    CHECK(loadDocumentText(
              R"({"vocab": "ui/1", "id": "r", "view": {"kind": "text", "text": "Sample type", "role": "label"}})")
              .has_value());
    auto const refused = loadDocumentText(
        R"({"vocab": "ui/1", "id": "r", "view": {"kind": "text", "text": "Sample type", "role": "labels"}})");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().path == "/view/role");
}

// Mutation: drop the keyValue's fieldLayout check (the grid layout loads).
TEST_CASE("ui document: a key-value's fieldLayout is inline or stacked, and its items' spans are checked",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "k", "view": {"kind": "keyValue", "fieldLayout": "stacked",
        "items": {"list": [{"obj": {"label": "Serial", "spans": {"list": [{"obj": {"text": "D-9", "mono": true}}]}}}]}}})")
              .has_value());
    auto const grid = loadDocumentText(R"({"vocab": "ui/1", "id": "k", "view": {"kind": "keyValue",
        "fieldLayout": "grid", "items": {"list": []}}})");
    REQUIRE_FALSE(grid.has_value());
    CHECK(grid.error().path == "/view/fieldLayout");
    auto const run = loadDocumentText(R"({"vocab": "ui/1", "id": "k", "view": {"kind": "keyValue",
        "items": {"list": [{"obj": {"label": "Serial", "spans": {"list": [{"obj": {"mono": true}}]}}}]}}})");
    REQUIRE_FALSE(run.has_value());
    CHECK(run.error().reason == "a run's record gives its `text`");
}

// Mutation: drop the text's refusal of `description` (the text loads), or refuse `tone` on a text again.
TEST_CASE("ui document: an input takes a description and a tone, and a text takes a tone but no description",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "d", "view": {"kind": "textInput",
        "description": "Required range 2–8 °C", "tone": {"if": [true, "err", null]}}})")
              .has_value());
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "d", "view": {"kind": "text", "text": "7",
        "role": "display", "tone": "err"}})")
              .has_value());
    auto const text = loadDocumentText(R"({"vocab": "ui/1", "id": "d", "view": {"kind": "text", "text": "x",
        "description": "y"}})");
    REQUIRE_FALSE(text.has_value());
    CHECK(text.error().path == "/view/description");
    CHECK(text.error().reason == "a text is not described; put the line in the text");
}

// Mutation: drop `labelHint` from `kFieldKeys` (the input is refused it as unknown), or the text's refusal of it (the
// text loads).
TEST_CASE("ui document: an input takes a label hint, and a text refuses one", "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "d", "view": {"kind": "textInput", "label": "Temperature",
        "required": true, "labelHint": "2–8 °C"}})")
              .has_value());
    auto const text = loadDocumentText(R"({"vocab": "ui/1", "id": "d", "view": {"kind": "text", "text": "x",
        "labelHint": "y"}})");
    REQUIRE_FALSE(text.has_value());
    CHECK(text.error().path == "/view/labelHint");
    CHECK(text.error().reason == "a text has no caption to hint after; put it in the text");
}

// Mutation: drop `tone` from the run keys (the first loads fail), drop the literal tone check (the pink run loads),
// or drop `subtitleSpans` / `descriptionSpans` from their keys (the last two are refused as unknown).
TEST_CASE("ui document: a run takes a tone, and a head's subtitle and an overlay's description take runs",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "text",
        "spans": {"list": [{"obj": {"text": "7", "tone": "err"}}, {"obj": {"text": "x", "tone": null}}]}}})")
              .has_value());
    auto const pink = loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "text",
        "spans": {"list": [{"obj": {"text": "7", "tone": "pink"}}]}}})");
    REQUIRE_FALSE(pink.has_value());
    CHECK(pink.error().reason == "a run's `tone` is neutral, info, ok, warn or err");
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "text",
        "spans": {"list": [{"obj": {"text": "7", "tone": {"ref": "t"}}}]}}, "state": {"t": {"init": "err"}}})")
              .has_value());
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "s", "title": "Instrument",
        "subtitleSpans": {"list": ["Instruments › ", {"obj": {"text": "EQ-0142", "mono": true}}]},
        "view": {"kind": "text", "text": "x"}})")
              .has_value());
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "dialog", "title": "Confirm",
        "description": "plain", "descriptionSpans": {"list": ["a ", {"obj": {"text": "b", "strong": true}}]},
        "children": []}})")
              .has_value());
    auto const noText = loadDocumentText(R"({"vocab": "ui/1", "id": "s", "view": {"kind": "drawer", "title": "t",
        "descriptionSpans": {"list": [{"obj": {"strong": true}}]}, "children": []}})");
    REQUIRE_FALSE(noText.has_value());
    CHECK(noText.error().reason == "a run's record gives its `text`");
}

// Mutation: drop `group` from the kinds (every document here is refused for its kind).
TEST_CASE("ui document: a group loads with its legend and children, and its keys are checked as a column's",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "g", "view": {"kind": "group", "id": "conditions",
        "label": "Condition on receipt", "required": true, "gap": 1, "description": "Container, seal and label.",
        "children": [{"kind": "checkbox", "label": "Container intact"}]}})")
              .has_value());
    auto const gap = loadDocumentText(R"({"vocab": "ui/1", "id": "g", "view": {"kind": "group", "label": "x",
        "gap": {"bogus": 1}, "children": []}})");
    REQUIRE_FALSE(gap.has_value());
    CHECK(gap.error().path.starts_with("/view/gap"));
    auto const column = loadDocumentText(R"({"vocab": "ui/1", "id": "g", "view": {"kind": "column",
        "gap": {"bogus": 1}, "children": []}})");
    REQUIRE_FALSE(column.has_value());
    CHECK(column.error().reason == gap.error().reason);
}

// Mutation: drop checkMultilineExtras (both documents load, and the icon's mount throws).
TEST_CASE("ui document: a multiline text input refuses a unit and an icon", "[ui][document]") {
    CHECK(
        loadDocumentText(R"({"vocab": "ui/1", "id": "u", "view": {"kind": "textInput", "label": "T", "unit": "°C"}})")
            .has_value());
    auto const unit = loadDocumentText(R"({"vocab": "ui/1", "id": "u", "view": {"kind": "textInput", "label": "T",
        "mode": "multiline", "unit": "°C"}})");
    REQUIRE_FALSE(unit.has_value());
    CHECK(unit.error().path == "/view/unit");
    CHECK(unit.error().reason == "a multiline input shows no unit");
    auto const icon = loadDocumentText(R"({"vocab": "ui/1", "id": "u", "view": {"kind": "textInput", "label": "T",
        "mode": "multiline", "icon": "search"}})");
    REQUIRE_FALSE(icon.has_value());
    CHECK(icon.error().path == "/view/icon");
}

// Mutation: accept `wrap` on a single-line input, or refuse it on a multiline one.
TEST_CASE("ui document: a multiline text input may turn wrapping off, a single-line one has none to turn off",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "w", "view": {"kind": "textInput", "label": "T",
        "mode": "multiline", "wrap": false}})")
              .has_value());
    auto const single = loadDocumentText(R"({"vocab": "ui/1", "id": "w", "view": {"kind": "textInput", "label": "T",
        "wrap": false}})");
    REQUIRE_FALSE(single.has_value());
    CHECK(single.error().path == "/view/wrap");
}

// Mutation: leave `dangerOutline` out of a button's emphases (the first document is refused).
TEST_CASE("ui document: dangerOutline, an outline badge and a segmented select load; other names are refused",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "c", "view": {"kind": "column", "children": [
        {"kind": "button", "label": "Reject", "emphasis": "dangerOutline"},
        {"kind": "badge", "text": "STAT", "tone": "err", "style": "outline"},
        {"kind": "badge", "text": "Routine", "style": "quiet"},
        {"kind": "select", "label": "Show", "style": "segmented", "options": {"list": []}}]}})")
              .has_value());
    auto const emphasis = loadDocumentText(R"({"vocab": "ui/1", "id": "c", "view": {"kind": "button", "label": "x",
        "emphasis": "outline"}})");
    REQUIRE_FALSE(emphasis.has_value());
    CHECK(emphasis.error().path == "/view/emphasis");
    auto const badge = loadDocumentText(R"({"vocab": "ui/1", "id": "c", "view": {"kind": "badge", "text": "x",
        "style": "ghost"}})");
    REQUIRE_FALSE(badge.has_value());
    CHECK(badge.error().path == "/view/style");
    auto const select = loadDocumentText(R"({"vocab": "ui/1", "id": "c", "view": {"kind": "select", "label": "x",
        "style": "radios"}})");
    REQUIRE_FALSE(select.has_value());
    CHECK(select.error().path == "/view/style");
    CHECK(select.error().reason == "`radios` is not one of the values of `style`");
}

// Mutation: drop checkEntryContent (the push button and the nested input load).
TEST_CASE("ui document: only a list entry holds content, and only display kinds", "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "button", "style": "item", "label": "x",
        "children": [{"kind": "column", "children": [{"kind": "text", "text": "a"}, {"kind": "badge", "text": "b"}]}]}})")
              .has_value());
    auto const push = loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "button", "label": "x",
        "children": [{"kind": "text", "text": "a"}]}})");
    REQUIRE_FALSE(push.has_value());
    CHECK(push.error().reason == "only a list entry holds content; a push button has a label");
    auto const input = loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "button", "style": "item",
        "label": "x", "children": [{"kind": "column", "children": [{"kind": "row", "children": [
          {"kind": "textInput", "label": "y"}]}]}]}})");
    REQUIRE_FALSE(input.has_value());
    CHECK(input.error().path == "/view/children/0/children/0/children/0");
    CHECK(input.error().reason == "an entry's content is read-only; put the control beside the entry");
    CHECK_FALSE(loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "button", "style": "item",
        "label": "x", "children": [{"kind": "banner", "text": "b"}]}})")
                    .has_value());
    auto const keys = loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "button", "style": "item",
        "label": "x", "children": [{"kind": "text", "text": "a", "keys": {"Enter": []}}]}})");
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().path == "/view/children/0/keys");
}

// Mutation: skip the pattern check (the four-M pattern loads).
TEST_CASE("ui document: the app document's formatting is checked, and a screen has none", "[ui][document]") {
    auto const app = loadDocumentText(R"({"vocab": "ui/1", "id": "app",
        "formatting": {"date": "dd-MMM-yyyy", "dateTime": "dd-MMM-yyyy HH:mm"}})");
    REQUIRE(app.has_value());
    CHECK(app->datePattern == "dd-MMM-yyyy");
    CHECK(app->dateTimePattern == "dd-MMM-yyyy HH:mm");
    auto const bad = loadDocumentText(R"({"vocab": "ui/1", "id": "app", "formatting": {"date": "dd-MMMM-yyyy"}})");
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().path == "/formatting/date");
    auto const screen = loadDocumentText(R"({"vocab": "ui/1", "id": "s", "formatting": {"date": "dd-MMM-yyyy"},
        "view": {"kind": "spacer"}})");
    REQUIRE_FALSE(screen.has_value());
    CHECK(screen.error().path == "/formatting");
}

// Mutation: leave `emphasis` out of checkMultilineExtras (the multiline document loads).
TEST_CASE("ui document: a text input's emphasis is normal or prominent, and a multiline one takes none",
          "[ui][document]") {
    CHECK(loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "textInput", "label": "Scan",
        "emphasis": "prominent"}})")
              .has_value());
    auto const multiline = loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "textInput",
        "label": "Note", "mode": "multiline", "emphasis": "prominent"}})");
    REQUIRE_FALSE(multiline.has_value());
    CHECK(multiline.error().path == "/view/emphasis");
    CHECK_FALSE(loadDocumentText(R"({"vocab": "ui/1", "id": "e", "view": {"kind": "textInput", "label": "Scan",
        "emphasis": "loud"}})")
                    .has_value());
}

// Mutation: ignore `LoadOptions::profile` in the validator -> the session-bound documents load.
TEST_CASE("ui document: the load options' expression profile refuses a form or function outside it",
          "[ui][document][profile]") {
    LoadOptions sessionFree;
    sessionFree.profile = morph::ui::ExpressionProfile::sessionFree();
    auto const text = [](std::string_view expression) {
        return R"({"vocab": "ui/1", "id": "p", "view": {"kind": "text", "text": )" + std::string{expression} + "}}";
    };
    for (std::string_view const expression :
         {R"({"env": "locale"})", R"({"session": "principal"})", R"({"t": "k", "fallback": "x"})"}) {
        CAPTURE(expression);
        // The same document loads under the default profile, so the profile is the only difference.
        REQUIRE(loadDocumentText(text(expression)).has_value());
        auto const refused = loadDocumentText(text(expression), sessionFree);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().path == "/view/text");
        CHECK(refused.error().reason.contains("is not available here"));
    }
    auto const nested = loadDocumentText(text(R"({"fn": "concat", "args": ["a", {"host": "title"}]})"), sessionFree);
    REQUIRE_FALSE(nested.has_value());
    CHECK(nested.error().path == "/view/text/args/1");
    // What a profile leaves in still loads.
    CHECK(loadDocumentText(text(R"({"fn": "concat", "args": ["a", "b"]})"), sessionFree).has_value());
}

TEST_CASE("ui document: a literal a typed state's type does not admit is refused as its set as it is as its init",
          "[ui][document]") {
    struct Case {
        std::string type;
        std::string literal;
        bool admitted;
    };
    // Every literal is tried as the state's init and as the value of a `set`: the two answer alike.
    std::vector<Case> const cases = {
        {.type = "int", .literal = "null", .admitted = false},
        {.type = "int", .literal = R"("a")", .admitted = false},
        {.type = "int", .literal = R"({"lit": ["a"]})", .admitted = false},
        {.type = "int", .literal = R"({"lit": {"x": 2}})", .admitted = false},
        {.type = "int", .literal = "3", .admitted = true},
        {.type = "int?", .literal = "null", .admitted = true},
        {.type = "decimal", .literal = "3", .admitted = true},
        {.type = "bool", .literal = "1", .admitted = false},
        {.type = "key", .literal = R"("a")", .admitted = true},
        {.type = "key", .literal = "true", .admitted = false},
        {.type = "list<int>", .literal = R"({"lit": ["a"]})", .admitted = false},
        {.type = "list<int>", .literal = R"({"lit": [1, null]})", .admitted = false},
        {.type = "list<int>", .literal = R"({"lit": [1, 2]})", .admitted = true},
        {.type = "list<int>", .literal = "null", .admitted = false},
        {.type = "list<int>?", .literal = "null", .admitted = true},
        {.type = "record", .literal = R"({"lit": {"x": 2}})", .admitted = true},
        {.type = "record", .literal = "1", .admitted = false},
    };
    auto const loads = [](std::string const& text) { return loadDocumentText(text).has_value(); };
    auto const admittedBy = [](std::string const& type) -> std::string {
        if (type.ends_with("?")) {
            return "null";
        }
        if (type.starts_with("list")) {
            return R"({"lit": []})";
        }
        if (type == "record") {
            return R"({"lit": {}})";
        }
        return type == "bool" ? "false" : "0";
    };
    for (Case const& item : cases) {
        CAPTURE(item.type, item.literal);
        // The other init is one the type admits whatever it is, so only the literal under test can be refused.
        std::string const admitted = admittedBy(item.type);
        std::string const asInit = R"({"vocab": "ui/1", "id": "s", "state": {"x": {"type": ")" + item.type +
                                   R"(", "init": )" + item.literal +
                                   R"(}}, "view": {"kind": "button", "label": "a"}})";
        std::string const asSet =
            R"({"vocab": "ui/1", "id": "s", "state": {"x": {"type": ")" + item.type + R"(", "init": )" + admitted +
            R"(}}, "view": {"kind": "button", "label": "a", "onClick": [{"set": "x", "value": )" + item.literal +
            "}]}}";
        CHECK(loads(asInit) == item.admitted);
        CHECK(loads(asSet) == item.admitted);
    }
}

TEST_CASE("ui document: a set with a path writes below state that is a record or untyped, and below nothing else",
          "[ui][document]") {
    auto const reason = [](std::string const& state, std::string const& target) {
        std::string const text = R"({"vocab": "ui/1", "id": "s", "state": {)" + state + R"(},
          "view": {"kind": "column", "children": [
            {"kind": "textInput", "id": "note"},
            {"kind": "button", "label": "a", "onClick": [{"set": ")" +
                                 target + R"(", "value": 2}]}]}})";
        auto const loaded = loadDocumentText(text);
        return loaded.has_value() ? std::string{"<loaded>"} : loaded.error().reason;
    };
    CHECK(reason(R"("count": {"type": "int", "init": 1})", "count.x") ==
          "`count` is int; a `set` with a path writes into a record");
    CHECK(reason(R"("xs": {"type": "list<int>", "init": {"lit": []}})", "xs.x") ==
          "`xs` is list<int>; a `set` with a path writes into a record");
    CHECK(reason(R"("count": {"type": "int?", "init": null})", "count.x.y") ==
          "`count` is int?; a `set` with a path writes into a record");
    CHECK(reason(R"("draft": {"type": "record?", "init": null})", "draft.x") == "<loaded>");
    CHECK(reason(R"("draft": {"type": "record", "init": {"lit": {}}})", "draft.x.y") == "<loaded>");
    CHECK(reason(R"("loose": {"init": 1})", "loose.x") == "<loaded>");
    CHECK(reason(R"("count": {"type": "int", "init": 1})", "note.anything") ==
          "`set` writes an input's draft whole; `note` takes no path");
}

// A must-understand key refuses the document wherever it appears, a form's field overlay included: as a field
// name, as a key of the overlay, and as a key of the overlay's `props` and `grid` records. The same overlays with
// ordinary keys load.
// Mutation: read a field overlay without the must-understand check -> `!mustHave` in an overlay loads.
TEST_CASE("ui document: a must-understand key inside a form's field overlay is refused", "[ui][document]") {
    auto const outcome = [](std::string_view fields) {
        auto const loaded = loadDocumentText(R"({"vocab": "ui/1", "id": "f", "models": {"m": {"type": "T"}},
            "components": {"Picker": {"host": "Picker", "version": 1,
                "props": {"value": "json", "label": "string", "required": "bool", "errors": "json", "size": "int"},
                "events": {"change": "any"}, "fallback": {"kind": "text", "text": "p"}}},
            "view": {"kind": "form", "model": "m", "action": "A", "fields": )" +
                                             std::string{fields} + "}}");
        return loaded.has_value() ? std::string{"<loaded>"} : loaded.error().path + ": " + loaded.error().reason;
    };
    CHECK(outcome(R"({"items": {"hidden": true}})") == "<loaded>");
    CHECK(outcome(R"({"items": {"component": "Picker", "props": {"size": 2}}})") == "<loaded>");
    for (auto const& [fields, at] : std::initializer_list<std::pair<std::string_view, std::string_view>>{
             {R"({"!items": {"hidden": true}})", "/view/fields/!items"},
             {R"({"items": {"!mustHave": true}})", "/view/fields/items/!mustHave"},
             {R"({"items": {"component": "Picker", "props": {"!size": 2}}})", "/view/fields/items/props/!size"},
             {R"({"items": {"grid": {"!mustHave": true}}})", "/view/fields/items/grid/!mustHave"},
         }) {
        CAPTURE(fields);
        CHECK(outcome(fields) == std::string{at} + ": the must-understand key `" +
                                     std::string{at.substr(at.rfind('/') + 1)} + "` is not part of ui/1");
    }
}

namespace {

using morph::ui::detail::checkDocumentChord;
using morph::ui::detail::Chord;
using morph::ui::detail::ChordError;
using morph::ui::detail::ChordKey;
using morph::ui::detail::ChordModifier;
using morph::ui::detail::DocumentChordError;
using morph::ui::detail::parseChord;
using morph::ui::testing::DocumentChord;

constexpr auto kCtrl = static_cast<std::uint8_t>(ChordModifier::Ctrl);
constexpr auto kShift = static_cast<std::uint8_t>(ChordModifier::Shift);

// The parser is constexpr, so a chord a header writes can be checked where it is written.
static_assert(parseChord("Ctrl++").value() ==
              Chord{.modifiers = kCtrl, .key = ChordKey::Character, .character = '+', .function = 0});

DocumentChord documentVerdict(std::string_view chord) {
    auto const checked = checkDocumentChord(chord);
    if (checked) {
        return DocumentChord::Accepted;
    }
    switch (checked.error()) {
        case DocumentChordError::Modifier:
            return DocumentChord::NotAChord;
        case DocumentChordError::KeyName:
            return DocumentChord::NoKeyName;
        case DocumentChordError::Reserved:
        default:
            // `default:` only for -Wswitch-default; every enumerator is listed, so -Wswitch-enum still names this
            // switch when one is added.
            return DocumentChord::Reserved;
    }
}

}  // namespace

// Mutation: compare names without regard to case, or drop `Home` from the named keys (a backend then reads a chord
// another refuses).
TEST_CASE("ui chords: the shared parser recognises exactly the backend set", "[ui][chord]") {
    for (morph::ui::testing::ChordCase const& chordCase : morph::ui::testing::kChordCases) {
        INFO(chordCase.chord);
        CHECK(parseChord(chordCase.chord).has_value() == chordCase.recognised);
    }
}

// Mutation: keep a letter's case, or read `Escape` as another key (two spellings of one chord then differ).
TEST_CASE("ui chords: one chord, however it is spelled, reads as one modifiers and key", "[ui][chord]") {
    CHECK(parseChord("Ctrl+s") == parseChord("Ctrl+S"));
    CHECK(parseChord("Shift+Ctrl+S") == parseChord("Ctrl+Shift+S"));
    CHECK(parseChord("Escape") == parseChord("Esc"));
    CHECK(parseChord("Ctrl+Shift+S").value() == Chord{.modifiers = static_cast<std::uint8_t>(kCtrl | kShift),
                                                      .key = ChordKey::Character,
                                                      .character = 'S',
                                                      .function = 0});
    CHECK(parseChord("F24").value() ==
          Chord{.modifiers = 0, .key = ChordKey::Function, .character = '\0', .function = 24});
    CHECK(parseChord("+").value().character == '+');
    CHECK(parseChord("Ctrl+Home").value().key == ChordKey::Home);
    CHECK(parseChord("Ctrl+-") != parseChord("Ctrl+="));
}

// Mutation: report every failure as a bad key name (a document's misspelled modifier is then told its key is wrong).
TEST_CASE("ui chords: an unknown name is refused, and the refusal says which part", "[ui][chord]") {
    CHECK(parseChord("ctrl+s").error() == ChordError::Modifier);
    CHECK(parseChord("Control+S").error() == ChordError::Modifier);
    CHECK(parseChord("Ctrl+Ctrl+S").error() == ChordError::Modifier);
    CHECK(parseChord("Ctrl+++").error() == ChordError::Modifier);
    CHECK(parseChord("Ctrl+Return").error() == ChordError::KeyName);
    CHECK(parseChord("Ctrl+").error() == ChordError::KeyName);
    CHECK(parseChord("").error() == ChordError::KeyName);
    CHECK(parseChord("F25").error() == ChordError::KeyName);
}

// Mutation: let the loader keep its own key list, or drop a reserved chord from `checkDocumentChord` (the loader and
// the check then disagree on a case).
TEST_CASE("ui chords: a document's keys accept exactly the document subset, as checkDocumentChord says",
          "[ui][chord]") {
    for (morph::ui::testing::ChordCase const& chordCase : morph::ui::testing::kChordCases) {
        INFO(chordCase.chord);
        CHECK(documentVerdict(chordCase.chord) == chordCase.document);
        std::string const document =
            R"({"vocab": "ui/1", "id": "chords", "view": {"kind": "text", "text": "x"}, "keys": {")" +
            std::string{chordCase.chord} + R"(": []}})";
        auto const loaded = loadDocumentText(document);
        switch (chordCase.document) {
            case DocumentChord::Accepted:
                CHECK(loaded.has_value());
                break;
            case DocumentChord::NotAChord:
                REQUIRE_FALSE(loaded.has_value());
                CHECK(loaded.error().reason.contains("is not a chord"));
                break;
            case DocumentChord::NoKeyName:
                REQUIRE_FALSE(loaded.has_value());
                CHECK(loaded.error().reason.contains("does not end in a key name"));
                break;
            case DocumentChord::Reserved:
                REQUIRE_FALSE(loaded.has_value());
                CHECK(loaded.error().reason.contains("is reserved for the workspace shell"));
                break;
            default:
                // `default:` only for -Wswitch-default; every enumerator is listed, so -Wswitch-enum still names this
                // switch when one is added.
                break;
        }
    }
}
