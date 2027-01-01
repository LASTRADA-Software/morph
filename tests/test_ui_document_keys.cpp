// SPDX-License-Identifier: Apache-2.0

// Every key the loader's table accepts does something. The cases come from that table (`nodeKinds`, `partKinds`,
// `findKind`, `commonKeys`, `fieldKeys`): for each key of each kind, a small screen is mounted and used without the
// key and with each of a few values of it, and at least two of those must differ in what the screen draws, sends,
// asks of its host, tells its shell or reports. A key the loader refuses on a kind is written down with its reason.
//
// `ui/corpus/document_keys.json` holds what the table cannot say: a screen each kind can be used in, and values of
// each key that are worth telling apart. A kind or a key it lacks fails, so a key cannot be added to the table without
// saying what it changes.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/table/state_store.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_corpus.hpp"
#include "ui_dump_support.hpp"
#include "ui_interpreter_support.hpp"
#include "ui_random_user_support.hpp"
#include "ui_table_support.hpp"

namespace {

using namespace morph::ui::testing;
namespace ui = morph::ui;
using ui::Json;
using ui::detail::KeySpec;
using ui::detail::Shape;

Json const& corpus() {
    static Json const loaded = loadCorpus(MORPH_UI_DOCUMENT_KEYS_CORPUS);
    return loaded;
}

Json::object_t const& objectOf(Json const& json) { return std::get<Json::object_t>(json.data); }

std::string textOf(Json const& json) { return glz::write_json(json).value_or("?"); }

std::string stringOf(Json const* json) { return json == nullptr ? std::string{} : std::get<std::string>(json->data); }

// `json` with every string that is `mark` replaced by `by`.
// NOLINTNEXTLINE(misc-no-recursion): a document is a tree.
Json withMark(Json const& json, std::string_view mark, Json const& by) {
    if (auto const* const text = std::get_if<std::string>(&json.data); text != nullptr && *text == mark) {
        return by;
    }
    Json out = json;
    if (auto* const list = std::get_if<Json::array_t>(&out.data)) {
        for (Json& each : *list) {
            each = withMark(each, mark, by);
        }
    } else if (auto* const object = std::get_if<Json::object_t>(&out.data)) {
        for (auto& [key, value] : *object) {
            value = withMark(value, mark, by);
        }
    }
    return out;
}

// `base` with the members of `over` laid over it.
Json laidOver(Json base, Json const* over) {
    if (over != nullptr) {
        for (auto const& [key, value] : objectOf(*over)) {
            std::get<Json::object_t>(base.data)[key] = value;
        }
    }
    return base;
}

// Where a key is given: a kind, or a part of one, and what the corpus says of it.
struct Place {
    std::string kind;
    bool part = false;
    Json const* entry = nullptr;
};

// How a key is tried.
struct Probe {
    std::vector<Json> values;
    // The node or part tried in place of the kind's own.
    Json const* instead = nullptr;
    // Members the kind has beside the key, in every try.
    Json const* with = nullptr;
    // The screen around the node, in place of the kind's own.
    std::string in;
    // Members of the document, over the screen's.
    Json const* top = nullptr;
    // The node that holds a part, in place of the kind's own, and members of it, over either's.
    Json const* node = nullptr;
    Json const* holder = nullptr;
    // Why the loader refuses the key on this kind; empty when it takes it.
    std::string refused;
    // Why the key does nothing on this kind, by the spec; empty when it does something.
    std::string silent;
    // Whether the screen reads something only the key declares, so it does not load without it.
    bool needed = false;
};

Probe probeOf(Json const* entry, KeySpec const& key) {
    Probe probe;
    Json const* values = entry;
    if (entry != nullptr && std::holds_alternative<Json::object_t>(entry->data)) {
        values = optionalMember(*entry, "values");
        probe.instead = optionalMember(*entry, "instead");
        probe.with = optionalMember(*entry, "with");
        probe.in = stringOf(optionalMember(*entry, "in"));
        probe.top = optionalMember(*entry, "top");
        probe.node = optionalMember(*entry, "node");
        probe.holder = optionalMember(*entry, "holder");
        probe.refused = stringOf(optionalMember(*entry, "refused"));
        probe.silent = stringOf(optionalMember(*entry, "silent"));
        probe.needed = optionalMember(*entry, "needed") != nullptr;
    }
    if (values != nullptr) {
        probe.values = std::get<Json::array_t>(values->data);
    } else if (key.shape == Shape::Commands) {
        probe.values = {member(corpus(), "commands")};
    } else if (key.shape == Shape::Flag || key.shape == Shape::Condition) {
        // Assigned: in braces the bool is the one item of a list.
        probe.values.resize(2);
        probe.values[0] = true;
        probe.values[1] = false;
    }
    return probe;
}

Json documentOf(Place const& place, Probe const& probe, std::string_view key, Json const* value) {
    Json subject = laidOver(
        probe.instead != nullptr ? *probe.instead : member(*place.entry, place.part ? "part" : "node"), probe.with);
    if (value == nullptr) {
        std::get<Json::object_t>(subject.data).erase(key);
    } else {
        std::get<Json::object_t>(subject.data)[std::string{key}] = *value;
    }
    std::string const own = stringOf(optionalMember(*place.entry, "in"));
    std::string const& name = !probe.in.empty() ? probe.in : own;
    Json document = laidOver(member(member(corpus(), "screens"), name.empty() ? "plain" : name),
                             optionalMember(*place.entry, "top"));
    if (place.part) {
        if (Json const* const holder = probe.node != nullptr ? probe.node : optionalMember(*place.entry, "node")) {
            document = withMark(document, "$node", laidOver(*holder, probe.holder));
        }
        document = withMark(document, "$part", subject);
    } else {
        document = withMark(document, "$node", subject);
    }
    return laidOver(std::move(document), probe.top);
}

// Runs a gesture; what the widget cannot do the backend refuses, as a window has no such place to press.
void attempt(std::function<void()> const& gesture) {
    try {
        gesture();
    } catch (std::logic_error const& refused) {
        if (!std::string_view{refused.what()}.starts_with("RecordingBackend:")) {
            throw;
        }
    }
}

// The actions the table's rows and edits do not have: a form of a definition record, with two members its values can
// go into, forms of a mass and a choice, and a derive action.
void addFormActions(TableHarness& h) {
    ui::ActionInfo const info{.modelType = "Lims_SampleModel"};
    std::string const values =
        R"({"type":"object","properties":{"definition":{"type":"string"},"version":{"type":"integer"},)"
        R"("fields":{"type":"object"}}})";
    addAction(h, "Lims_SaveResult",
              R"({"type":"object","properties":{"sampleId":{"type":"integer"},"values":)" + values + R"(,"others":)" +
                  values + "}}",
              info);
    addAction(h, "Lims_GradeSample",
              R"({"type":"object","properties":{"mass":{"type":["object","null"],"title":"Mass","x-decimalPlaces":3,)"
              R"("ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"},)"
              R"("x-unitAlternatives":[{"id":"g","display":"g","decimals":1,"num":1,"den":1000}],"x-order":0},)"
              R"("grade":{"enum":["a","b",null],"title":"Grade","x-order":1}}})",
              info);
    addAction(h, "Lims_GradeSpecimens",
              R"({"type":"object","properties":{"specimens":{"type":"array","title":"Specimens","items":)"
              R"({"type":"object","properties":{"grade":{"enum":["a","b",null],"title":"Grade"}}}}}})",
              info);
    // The capture a collection's editor and a wizard's first step send, with a button that sends it.
    addAction(h, "Lims_CaptureConcentration",
              R"({"type":"object","x-submitMode":"explicit","properties":{"sampleId":{"type":"integer","x-order":0},)"
              R"("note":{"type":["string","null"],"x-order":1}},"required":["sampleId"]})",
              info);
    addAction(h, "Lims_DeriveSample", R"({"type":"object","properties":{"body":{"type":"object"}}})", info);
}

// One client that mounts one document and uses all of it, always in the same order.
class Use {
public:
    Use() : _dice{1}, _store{std::make_shared<GatedTableStateStore>(storeExecutor(), "")}, _harness{_store} {
        _store->release();
        addTableActions(_harness);
        addFormActions(_harness);
        _host.backends = {"other"};
        _host.commands = {"fired"};
        _harness.backend.loadsComponents({"Gauge"});
        _harness.session.setPermitted({"Lims_CaptureConcentration", "Lims_ConfirmSample", "Lims_DeleteSample",
                                       "Lims_DeriveSample", "Lims_GradeSample", "Lims_SaveResult",
                                       "Lims_EditSpecimenCount", "Lims_EditSpecimenRow", "Lims_RecordSpecimens",
                                       "Lims_TagRow", "Lims_TagRows", "Lims_WeighSample"});
    }

    // Why the document does not load, else nothing.
    std::optional<std::string> load(Json const& json) {
        auto loaded = ui::loadDocument(json, ui::LoadOptions{.catalog = _harness.session.options().catalog});
        if (!loaded) {
            return loaded.error().path + ": " + loaded.error().reason;
        }
        _document = std::make_shared<ui::Document const>(std::move(*loaded));
        return std::nullopt;
    }

    // What is there once the screen is mounted and its calls are answered.
    std::string mounted() {
        if (_document->id == "app") {
            auto app = _interpreter.mountApp(_document);
            REQUIRE(app.has_value());
            _app = std::move(*app);
        } else {
            auto screen = _interpreter.mount(_document, {}, _harness.backend, {});
            if (!screen) {
                FAIL(screen.error().message());
            }
            _screen = std::move(*screen);
        }
        _harness.settle();
        note();
        answerAll();
        note();
        return _seen;
    }

    // What happened when everything on it was used too.
    std::string used() {
        if (_screen == nullptr) {
            return _seen;
        }
        for (ui::HeadTool const& tool : _screen->tools()) {
            _screen->editTool(tool.id, ui::Value{"a"});
            _screen->submitTool(tool.id);
            answerAll();
        }
        for (ui::HeadAction const& action : _screen->actions()) {
            _screen->runAction(action.id);
            answerAll();
        }
        for (ui::HeadMenuEntry const& entry : _screen->menu()) {
            _screen->chooseMenuEntry(entry.id);
            answerAll();
        }
        note();
        for (auto const& gesture : gestures()) {
            for (int widget = 1; widget < 400; ++widget) {
                if (!_harness.backend.exists(widget)) {
                    continue;
                }
                attempt([&] { gesture(widget); });
                answerAll();
            }
            note();
        }
        _harness.advance(std::chrono::seconds{2});
        answerAll();
        note();
        return _seen;
    }

private:
    using Gesture = std::function<void(int)>;

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one line per gesture
    std::vector<Gesture> gestures() {
        RecordingBackend& b = _harness.backend;
        std::vector<Gesture> all;
        all.emplace_back([&b](int w) { b.hover(w); });
        all.emplace_back([this](int w) { table(w); });
        all.emplace_back([&b](int w) { b.choose(w, ui::Key{std::string{"b"}}); });
        all.emplace_back([&b](int w) { b.chooseIndex(w, 1); });
        all.emplace_back([&b](int w) { b.expand(w, b.prop(w, "open") != "true"); });
        all.emplace_back([&b](int w) { b.collapse(w, b.prop(w, "collapsed") != "true"); });
        all.emplace_back([&b](int w) { b.press(w, "Ctrl+M"); });
        all.emplace_back([&b](int w) { b.press(w, "Enter"); });
        all.emplace_back([&b](int w) { b.edit(w, "1.234"); });
        all.emplace_back([&b](int w) { b.commit(w); });
        all.emplace_back([&b](int w) { b.submit(w, "12"); });
        all.emplace_back([&b](int w) { b.toggle(w); });
        all.emplace_back([&b](int w) { b.open(w); });
        all.emplace_back([&b](int w) { b.search(w, "1"); });
        all.emplace_back([&b](int w) { b.chooseMenuEntry(w, {0}); });
        all.emplace_back([&b](int w) { b.chooseMenuEntry(w, {0, 0}); });
        all.emplace_back([&b](int w) { b.setDateTime(w, std::nullopt); });
        all.emplace_back([&b](int w) { b.slide(w, 3); });
        all.emplace_back([&b](int w) { b.dragSlider(w, 5); });
        all.emplace_back([&b](int w) { b.pressImage(w, 0.5, 0.5); });
        all.emplace_back([&b](int w) { b.activateRegion(w, "r"); });
        all.emplace_back([&b](int w) { b.pressTreeRow(w, ui::Key{std::int64_t{1}}); });
        all.emplace_back([&b](int w) { b.toggleTreeRow(w, ui::Key{std::int64_t{1}}); });
        all.emplace_back([&b](int w) { b.typeColor(w, "#00ff00"); });
        all.emplace_back([&b](int w) { b.pickSwatch(w, 0); });
        all.emplace_back([&b](int w) { b.pick(w, "/tmp/a.txt"); });
        all.emplace_back([&b](int w) { b.dropFiles(w, {"/tmp/a.txt"}); });
        all.emplace_back([&b](int w) { b.raiseEvent(w, "picked", "i:4"); });
        all.emplace_back([&b](int w) { b.clickRow(w, ui::Key{std::int64_t{1}}); });
        all.emplace_back([&b](int w) { b.ctrlClickRow(w, ui::Key{std::int64_t{2}}); });
        all.emplace_back([&b](int w) { b.activateRow(w, ui::Key{std::int64_t{1}}); });
        all.emplace_back([&b](int w) { b.clickHeader(w, 0); });
        all.emplace_back([&b](int w) { b.clickHeader(w, 1, ui::HeaderClick::Shift); });
        all.emplace_back([&b](int w) { b.moveColumn(w, 0, 1); });
        all.emplace_back([&b](int w) { b.clickFilter(w, 0); });
        all.emplace_back([&b](int w) { b.edit(w, "12"); });
        all.emplace_back([&b](int w) { b.click(w); });
        all.emplace_back([this](int w) { drags(w); });
        all.emplace_back([&b](int w) { b.dismiss(w); });
        return all;
    }

    // A table's menus, listed; its first cells typed into and walked; its cells copied.
    void table(int widget) {
        RecordingBackend& b = _harness.backend;
        if (b.kindOf(widget) != "Table") {
            return;
        }
        for (std::size_t column = 0; column < 3; ++column) {
            attempt([&] { list(b.menuOf(widget, column)); });
            attempt([&] { list(b.rightClickCell(widget, ui::Key{std::int64_t{1}}, column)); });
        }
        attempt([&] { b.chooseCellMenu(widget, ui::Key{std::int64_t{1}}, 0, {"Mark"}); });
        attempt([&] { b.chooseMenu(widget, 0, {"Mark"}); });
        answerAll();
        for (std::string_view const chord : {"Enter", "Tab", "Enter", "Tab"}) {
            // The cell typed into next is the one the chord moved to.
            for (std::string const& text : {std::string{"7"}, std::string{"8"}}) {
                attempt([&] {
                    if (text == "7") {
                        b.clickCell(widget, 0, 0);
                        answerAll();
                    }
                    b.typeInto(widget, text);
                    b.press(widget, std::string{chord});
                });
                answerAll();
                note();
            }
        }
        for (std::size_t row = 0; row < 3; ++row) {
            attempt([&] { b.clickCell(widget, row, 1, true); });
            attempt([&] { b.press(widget, "Ctrl+Enter"); });
            answerAll();
        }
        attempt([&] { b.pressCopy(widget); });
        _seen += b.clipboardText() + "\n";
    }

    // NOLINTNEXTLINE(misc-no-recursion): a submenu is a menu.
    void list(std::vector<ui::MenuEntry> const& entries) {
        for (ui::MenuEntry const& entry : entries) {
            _seen += "entry " + entry.label + (entry.enabled ? "\n" : " off\n");
            list(entry.items);
        }
    }

    void drags(int source) {
        for (int target = 1; target < 60; ++target) {
            for (ui::DropPosition const position :
                 {ui::DropPosition::Before, ui::DropPosition::Into, ui::DropPosition::After}) {
                if (_harness.backend.exists(source) && _harness.backend.exists(target) && source != target) {
                    attempt([&] { _harness.backend.drag(source, target, position); });
                }
            }
        }
    }

    void answerAll() {
        _harness.settle();
        for (std::size_t round = 0; round < 40; ++round) {
            bool answered = false;
            for (std::size_t index = 0; index < _harness.dispatcher.calls.size(); ++index) {
                if (!_harness.dispatcher.calls[index].answered) {
                    answer(index);
                    answered = true;
                }
            }
            _harness.settle();
            for (auto& [reference, done] : std::exchange(_host.fetches, {})) {
                done(ui::InlineFile{.name = reference, .mediaType = "image/png", .bytes = "abc"});
                answered = true;
            }
            _harness.settle();
            if (!answered) {
                return;
            }
        }
    }

    void answer(std::size_t index) {
        ScriptedDispatcher& dispatcher = _harness.dispatcher;
        std::string const action = dispatcher.calls[index].action;
        if (action == "Table.samples.describe") {
            dispatcher.reply(index, _table.describe());
        } else if (action == "Table.samples") {
            auto page = _table.page(dispatcher.calls[index].body);
            if (!page) {
                FAIL("the table refuses a query: " << page.error());
            }
            dispatcher.reply(index, std::move(*page));
        } else if (Json const* const reply = optionalMember(member(corpus(), "replies"), action)) {
            dispatcher.reply(index, textOf(*reply));
        } else {
            dispatcher.fail(index);
        }
    }

    static std::string shown(std::vector<ui::TextSpan> const& spans) {
        return ui::testing::detail::formatSpans(spans);
    }

    // Appends what the screen shows now, and what it has asked of everyone, where that differs from the last note.
    void note() {
        std::string now = withoutNumbers(_harness.backend.dump());
        if (_screen != nullptr) {
            head(now);
        }
        if (_app != nullptr) {
            for (ui::NavigationBadge const& badge : _app->navigationBadges().get()) {
                now += std::format("navigation {} {} {}\n", badge.screen, badge.text, static_cast<int>(badge.tone));
            }
        }
        now += "focus " +
               (_harness.backend.focused() == 0 ? std::string{"none"}
                                                : _harness.backend.kindOf(_harness.backend.focused())) +
               "\n";
        if (_store->loads() != 0) {
            now += "state of " + _store->lastLoadKey().qualifier + " " + _store->lastSaved() + "\n";
        }
        for (std::string const& line : _host.log) {
            now += line + "\n";
        }
        for (ScriptedDispatcher::Call const& call : _harness.dispatcher.calls) {
            now += call.action + " " + call.instanceKey + " " + call.body + "\n";
        }
        for (ui::Refusal const& refusal : _diagnostics) {
            now += "reported " + refusal.path + ": " + refusal.reason + "\n";
        }
        if (now != _last) {
            _seen += now + "----\n";
            _last = std::move(now);
        }
    }

    void head(std::string& now) const {
        now += std::format("edge {} {}\n", _screen->pageEdge(), _screen->headJoined());
        for (ui::HeadBadge const& badge : _screen->status()) {
            now += std::format("badge {} {} {}\n", static_cast<int>(badge.tone), badge.text, badge.icon);
        }
        for (ui::HeadAction const& action : _screen->actions()) {
            now += std::format("action {} {} {} {} {} {}\n", action.id, action.label, action.icon, action.iconOnly,
                               static_cast<int>(action.emphasis), action.enabled);
        }
        for (ui::HeadTool const& tool : _screen->tools()) {
            now += std::format("tool {} {} {} {} {} {} {} {}\n", tool.id, static_cast<int>(tool.kind), tool.label,
                               tool.value, tool.placeholder, tool.options.size(), tool.width, tool.enabled);
            now += tool.selected ? "selected\n" : "";
        }
        menu(now, _screen->menu());
    }

    // NOLINTNEXTLINE(misc-no-recursion): a submenu is a menu.
    static void menu(std::string& now, std::vector<ui::HeadMenuEntry> const& entries) {
        for (ui::HeadMenuEntry const& entry : entries) {
            std::string_view const checked = entry.checked.has_value() ? "set" : "none";
            bool const on = entry.checked.value_or(false);
            now += std::format("menu {} {} {} {} {} {} {} {} {}\n", entry.id, entry.label, entry.icon, entry.keys,
                               checked, on, entry.enabled, entry.separator, entry.description);
            menu(now, entry.items);
        }
    }

    Dice _dice;
    RandomTable _table{_dice};
    std::shared_ptr<GatedTableStateStore> _store;
    TableHarness _harness;
    RecordingHost _host;
    std::vector<ui::Refusal> _diagnostics;
    ui::Interpreter _interpreter{
        _harness.session, _harness.dispatcher,
        ui::InterpreterOptions{.host = &_host,
                               .diagnostics = [this](ui::Refusal const& each) { _diagnostics.push_back(each); }}};
    std::shared_ptr<ui::Document const> _document;
    std::unique_ptr<ui::Screen> _screen;
    std::unique_ptr<ui::AppRoot> _app;
    std::string _seen;
    std::string _last;
};

// What a key did: empty when it did what the corpus says, else what is wrong.
std::string verdict(Place const& place, KeySpec const& key, Json const* entry) {
    Probe const probe = probeOf(entry, key);
    if (probe.values.empty()) {
        return "the corpus gives no values of it";
    }
    bool const required = (key.flags & ui::detail::kRequired) != 0;
    std::vector<Json> documents;
    if (!required && !probe.needed) {
        documents.push_back(documentOf(place, probe, key.key, nullptr));
    } else if (std::string const why = Use{}.load(documentOf(place, probe, key.key, nullptr)).value_or("");
               why.empty()) {
        return "the screen loads without it, though the corpus or the table says it is needed";
    }
    for (Json const& value : probe.values) {
        documents.push_back(documentOf(place, probe, key.key, &value));
    }
    if (!probe.refused.empty()) {
        for (std::size_t index = required || probe.needed ? 0 : 1; index < documents.size(); ++index) {
            std::string const why = Use{}.load(documents[index]).value_or("it loads");
            if (!why.contains(probe.refused)) {
                return "is to be refused with \"" + probe.refused + "\", but " + why;
            }
        }
        return {};
    }
    std::vector<std::unique_ptr<Use>> uses;
    std::set<std::string> seen;
    for (Json const& document : documents) {
        Use& use = *uses.emplace_back(std::make_unique<Use>());
        if (auto const why = use.load(document)) {
            return "a try does not load: " + *why + "\n    " + textOf(document);
        }
        seen.insert(use.mounted());
    }
    bool changes = seen.size() > 1 || (probe.needed && !probe.values.empty());
    if (!changes) {
        seen.clear();
        for (std::unique_ptr<Use> const& use : uses) {
            seen.insert(use->used());
        }
        changes = seen.size() > 1;
    }
    if (!probe.silent.empty()) {
        return changes ? "changes something, though the corpus says it does not: " + probe.silent : std::string{};
    }
    return changes ? std::string{} : "is accepted and changes nothing\n    " + textOf(documents.back());
}

// The corpus's entry for a key of a kind: the kind's own, else the one every kind shares.
Json const* entryOf(Place const& place, std::string_view key, std::string_view shared) {
    if (Json const* const keys = optionalMember(*place.entry, "keys")) {
        if (Json const* const own = optionalMember(*keys, key)) {
            return own;
        }
    }
    return shared.empty() ? nullptr : optionalMember(member(corpus(), shared), key);
}

std::vector<Place> places(bool part) {
    std::vector<Place> all;
    Json const& entries = member(corpus(), part ? "parts" : "kinds");
    for (std::string_view const kind : part ? ui::partKinds() : ui::nodeKinds()) {
        all.push_back(Place{.kind = std::string{kind}, .part = part, .entry = optionalMember(entries, kind)});
    }
    return all;
}

// Checks every key of `keys` on every place, and lists what is wrong in one failure.
void checkKeys(std::vector<Place> const& all,
               std::function<std::span<KeySpec const>(ui::detail::KindSpec const&)> const& keys,
               std::string_view shared = {}) {
    std::string wrong;
    std::size_t tried = 0;
    for (Place const& place : all) {
        ui::detail::KindSpec const* const spec = ui::detail::findKind(place.kind, place.part);
        REQUIRE(spec != nullptr);
        for (KeySpec const& key : keys(*spec)) {
            std::string const what = place.entry == nullptr ? "the corpus has no screen for the kind"
                                                            : verdict(place, key, entryOf(place, key.key, shared));
            if (!what.empty()) {
                wrong += std::format("`{}` `{}`: {}\n", place.kind, key.key, what);
            }
            ++tried;
        }
    }
    CHECK(tried > 0);
    INFO(wrong);
    CHECK(wrong.empty());
}

std::vector<Place> half(std::vector<Place> all, bool second) {
    auto const middle = all.begin() + static_cast<std::ptrdiff_t>(all.size() / 2);
    return second ? std::vector<Place>(middle, all.end()) : std::vector<Place>(all.begin(), middle);
}

}  // namespace

// Mutation: drop the read of a key in the interpreter, such as a chart's `yLabel`; that key is listed.
TEST_CASE("ui document keys: every key of a node kind changes something or is refused", "[ui][document][keys]") {
    checkKeys(places(false), [](ui::detail::KindSpec const& spec) { return spec.keys; });
}

// Mutation: drop the read of a table column's `tooltip`; that key is listed.
TEST_CASE("ui document keys: every key of a part changes something or is refused", "[ui][document][keys]") {
    checkKeys(places(true), [](ui::detail::KindSpec const& spec) { return spec.keys; });
}

// Mutation: drop `ScreenCore::fieldOf`'s read of `labelHint`; it is listed for every input.
TEST_CASE("ui document keys: every input decoration changes something or is refused", "[ui][document][keys]") {
    checkKeys(
        places(false),
        [](ui::detail::KindSpec const& spec) {
            return (spec.flags & ui::detail::kField) != 0 ? ui::detail::fieldKeys() : std::span<KeySpec const>{};
        },
        "field");
}

// Mutation: leave `tooltip` out of the hints the interpreter gives a node; it is listed for every kind.
TEST_CASE("ui document keys: every common key changes something or is refused, first kinds", "[ui][document][keys]") {
    checkKeys(
        half(places(false), false), [](ui::detail::KindSpec const&) { return ui::detail::commonKeys(); }, "common");
}

// Mutation: as above; the kinds of the table's second half are listed.
TEST_CASE("ui document keys: every common key changes something or is refused, last kinds", "[ui][document][keys]") {
    checkKeys(
        half(places(false), true), [](ui::detail::KindSpec const&) { return ui::detail::commonKeys(); }, "common");
}

// An entry for a kind or a key the table no longer has is an entry nobody runs.
// Mutation: rename a key in the table, such as a chart's `yLabel`; its entry no longer resolves.
TEST_CASE("ui document keys: the corpus names only kinds and keys of the table", "[ui][document][keys]") {
    for (bool const part : {false, true}) {
        for (auto const& [kind, entry] : objectOf(member(corpus(), part ? "parts" : "kinds"))) {
            INFO(kind);
            ui::detail::KindSpec const* const spec = ui::detail::findKind(kind, part);
            REQUIRE(spec != nullptr);
            Json const* const keys = optionalMember(entry, "keys");
            if (keys == nullptr) {
                continue;
            }
            for (auto const& [key, probe] : objectOf(*keys)) {
                INFO(key);
                auto const listed = [&key](std::span<KeySpec const> specs) {
                    return std::ranges::find(specs, std::string_view{key}, &KeySpec::key) != specs.end();
                };
                bool const common = !part && listed(ui::detail::commonKeys());
                bool const field = (spec->flags & ui::detail::kField) != 0 && listed(ui::detail::fieldKeys());
                CHECK((listed(spec->keys) || common || field));
            }
        }
    }
}
