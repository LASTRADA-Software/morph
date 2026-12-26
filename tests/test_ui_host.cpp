// SPDX-License-Identifier: Apache-2.0

// The host contract (spec 6 §4) and the close protocol (§3), through DocumentScreenHost: a fake shell mounts, reads
// title, dirty and identity, closes with and without a veto, and receives navigate (spec 6 §12, "Lifecycle" and
// "Host contract").

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <morph/ui/host.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"

using morph::ui::CloseChoice;
using morph::ui::CloseGuard;
using morph::ui::Document;
using morph::ui::DocumentScreenHost;
using morph::ui::DocumentScreenHostOptions;
using morph::ui::ParamMap;
using morph::ui::ScreenHandle;
using morph::ui::Value;
using morph::ui::testing::Harness;
using morph::ui::testing::loadOrFail;

namespace {

/// A note: its title and dirty follow its state, its identity is its param.
constexpr std::string_view kNote = R"({
  "vocab": "ui/1", "id": "note", "params": { "noteId": "int" },
  "identity": { "ref": "noteId" }, "title": { "ref": "name" }, "dirty": { "ref": "changed" },
  "state": { "name": { "init": "Draft" }, "changed": { "init": false } },
  "onUnmount": [ { "notify": "unmounted" } ],
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "rename", "label": "rename", "onClick": [ { "set": "name", "value": "Renamed" } ] },
    { "kind": "button", "testId": "edit", "label": "edit", "onClick": [ { "set": "changed", "value": true } ] },
    { "kind": "button", "testId": "go", "label": "go",
      "onClick": { "navigate": "note", "params": { "obj": { "noteId": 8 } } } } ] } })";

/// A screen that saves on close, and keeps itself open when `keep` is set, after the save has answered.
constexpr std::string_view kSaving = R"({
  "vocab": "ui/1", "id": "saving", "identity": { "ref": "name" },
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "keep": { "init": false }, "name": { "init": "s" } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} } } },
  "onClose": [ { "notify": "closing" },
               { "seq": [ { "run": "save" }, { "if": [ { "ref": "keep" }, [ { "cancelClose": true } ] ] } ] } ],
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "keep", "label": "keep", "onClick": [ { "set": "keep", "value": true } ] },
    { "kind": "button", "testId": "upload", "label": "upload",
      "onClick": [ { "upload": "/tmp/a.csv", "to": "save", "as": "ref" } ] } ] } })";

/// A draft that saves through `onSave`: the save's success clears `dirty`, its failure leaves it.
constexpr std::string_view kDraft = R"({
  "vocab": "ui/1", "id": "draft", "dirty": { "ref": "changed" },
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "changed": { "init": false } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} },
                           "onSuccess": [ { "set": "changed", "value": false } ] } },
  "onSave": [ { "notify": "saving" }, { "run": "save" } ],
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "edit", "label": "edit", "onClick": [ { "set": "changed", "value": true } ] } ] } })";

/// A screen whose onClose uploads a file to its save, or downloads one: the close waits for the transfer.
constexpr std::string_view kTransferring = R"({
  "vocab": "ui/1", "id": "transferring", "params": { "download": "bool" },
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} } } },
  "onClose": [ { "if": [ { "ref": "download" },
                         [ { "download": "ref-1", "save": "dialog", "name": "a.csv" } ],
                         [ { "upload": "/tmp/a.csv", "to": "save", "as": "ref" } ] ] } ],
  "view": { "kind": "text", "text": "x" } })";

/// A draft whose onSave uploads the file its save attaches; the save's success clears `dirty`.
constexpr std::string_view kUploadDraft = R"({
  "vocab": "ui/1", "id": "uploadDraft", "dirty": { "ref": "changed" },
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "changed": { "init": false } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} },
                           "onSuccess": [ { "set": "changed", "value": false } ] } },
  "onSave": [ { "upload": "/tmp/a.csv", "to": "save", "as": "ref" } ],
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "edit", "label": "edit", "onClick": [ { "set": "changed", "value": true } ] } ] } })";

/// A screen that opens a chooser as a dialog and takes its answer.
constexpr std::string_view kOpener = R"({
  "vocab": "ui/1", "id": "opener", "title": { "ref": "picked" },
  "state": { "picked": { "init": "none" } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "pick", "label": "pick",
      "onClick": { "navigate": "chooser", "params": { "obj": { "from": "opener" } }, "as": "dialog",
                   "onResult": [ { "set": "picked", "value": { "ref": "event" } } ],
                   "onCancel": [ { "set": "picked", "value": "cancelled" } ] } } ] } })";

/// The chooser: it answers with a value, or closes itself without one.
constexpr std::string_view kChooser = R"({
  "vocab": "ui/1", "id": "chooser", "params": { "from": "string" },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "choose", "label": "choose", "onClick": [ { "return": "apple" } ] },
    { "kind": "button", "testId": "dismiss", "label": "dismiss", "onClick": [ { "close": "self" } ] } ] } })";

/// A screen whose root is a `switch` on its width: a pinned-style root at `compact`, a plain column at `medium`, two
/// nodes at `narrow`, and a pinned-style default.
constexpr std::string_view kEdged = R"({
  "vocab": "ui/1", "id": "edged",
  "state": { "w": { "init": "compact" } },
  "view": { "kind": "switch", "on": { "ref": "w" },
    "cases": [
      { "when": "compact", "children": [ { "kind": "column", "pageEdge": true, "children": [
        { "kind": "button", "testId": "medium", "label": "medium", "onClick": [ { "set": "w", "value": "medium" } ] },
        { "kind": "button", "testId": "narrow", "label": "narrow", "onClick": [ { "set": "w", "value": "narrow" } ] },
        { "kind": "button", "testId": "other", "label": "other", "onClick": [ { "set": "w", "value": "other" } ] } ] } ] },
      { "when": "medium", "children": [ { "kind": "column", "children": [] } ] },
      { "when": "narrow", "children": [ { "kind": "column", "pageEdge": true, "children": [] },
                                        { "kind": "column", "pageEdge": true, "children": [] } ] } ],
    "default": [ { "kind": "column", "pageEdge": true, "children": [] } ] } })";

/// A screen that asks a second question with the first one's answer.
constexpr std::string_view kChain = R"({
  "vocab": "ui/1", "id": "chain", "title": { "ref": "picked" },
  "state": { "picked": { "init": "none" } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "ask", "label": "ask",
      "onClick": { "navigate": "chooser", "params": { "obj": { "from": "first" } }, "as": "dialog",
                   "onResult": [ { "navigate": "chooser", "params": { "obj": { "from": "second" } }, "as": "dialog",
                                   "onResult": [ { "set": "picked", "value": { "ref": "event" } } ] } ] } } ] } })";

/// A screen that asks one which knows its answer as it opens.
constexpr std::string_view kAsker = R"({
  "vocab": "ui/1", "id": "asker", "title": { "ref": "picked" },
  "state": { "picked": { "init": "none" } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "ask", "label": "ask",
      "onClick": { "navigate": "known", "as": "dialog", "onResult": [ { "set": "picked", "value": { "ref": "event" } } ],
                   "onCancel": [ { "set": "picked", "value": "cancelled" } ] } } ] } })";

/// The screen `asker` asks: it answers from its onMount.
constexpr std::string_view kKnown = R"({
  "vocab": "ui/1", "id": "known", "onMount": [ { "return": "kiwi" } ], "view": { "kind": "text", "text": "x" } })";

/// The chooser as a customiser redraws it.
constexpr std::string_view kChooserDraft = R"({
  "vocab": "ui/1", "id": "chooser", "params": { "from": "string" },
  "view": { "kind": "button", "testId": "drafted", "label": "choose", "onClick": [ { "return": "pear" } ] } })";

/// A screen whose onClose changes a state, and whose watch on that state saves.
constexpr std::string_view kWatchSaves = R"({
  "vocab": "ui/1", "id": "watchSaves",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "leaving": { "init": false } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} } } },
  "watch": [ { "on": { "ref": "leaving" }, "do": [ { "run": "save" } ] } ],
  "onClose": [ { "set": "leaving", "value": true } ],
  "view": { "kind": "text", "text": "x" } })";

/// A shell over the harness: it records what it is asked to navigate to, and decides the close guard by a script.
class Shell final : public DocumentScreenHost {
public:
    Shell(Harness& harness, std::optional<bool> guardAnswer)
        : DocumentScreenHost{harness.session, harness.dispatcher, options(harness, scripted(guardAnswer, this), {})} {}

    Shell(Harness& harness, CloseGuard guard, std::function<void(ScreenHandle&)> saveFailed)
        : DocumentScreenHost{harness.session, harness.dispatcher,
                             options(harness, std::move(guard), std::move(saveFailed))} {}

    void onNavigate(std::string_view screenId, ParamMap const& params) override {
        navigated.emplace_back(std::string{screenId}, params);
    }

    void onNavigate(morph::ui::NavigateRequest const& request) override {
        as.push_back(request.as);
        DocumentScreenHost::onNavigate(request);
        if (onAsked) {
            onAsked();
        }
    }

    void onScreenClosed(ScreenHandle& screen) override {
        static_cast<void>(screen);
        ++closedThemselves;
    }

    using DocumentScreenHost::settleCall;

    std::vector<std::pair<std::string, ParamMap>> navigated;
    std::vector<std::string> as;
    /// Runs inside the request, for a host that shows the screen before it returns.
    std::function<void()> onAsked;
    int closedThemselves = 0;
    int guarded = 0;

private:
    static CloseGuard scripted(std::optional<bool> guardAnswer, Shell* self) {
        if (!guardAnswer) {
            return {};
        }
        return [self, answer = *guardAnswer](ScreenHandle&, std::function<void(CloseChoice)> const& choose) {
            ++self->guarded;
            choose(answer ? CloseChoice::Discard : CloseChoice::Cancel);
        };
    }

    static DocumentScreenHostOptions options(Harness& harness, CloseGuard guard,
                                             std::function<void(ScreenHandle&)> saveFailed) {
        static std::map<std::string, std::shared_ptr<Document const>, std::less<>> const documents{
            {"note", loadOrFail(kNote, morph::ui::testing::corpusCatalog())},
            {"saving", loadOrFail(kSaving, morph::ui::testing::corpusCatalog())},
            {"draft", loadOrFail(kDraft, morph::ui::testing::corpusCatalog())},
            {"transferring", loadOrFail(kTransferring, morph::ui::testing::corpusCatalog())},
            {"uploadDraft", loadOrFail(kUploadDraft, morph::ui::testing::corpusCatalog())},
            {"edged", loadOrFail(kEdged, morph::ui::testing::corpusCatalog())},
            {"opener", loadOrFail(kOpener, morph::ui::testing::corpusCatalog())},
            {"chain", loadOrFail(kChain, morph::ui::testing::corpusCatalog())},
            {"asker", loadOrFail(kAsker, morph::ui::testing::corpusCatalog())},
            {"known", loadOrFail(kKnown, morph::ui::testing::corpusCatalog())},
            {"watchSaves", loadOrFail(kWatchSaves, morph::ui::testing::corpusCatalog())},
            {"chooser", loadOrFail(kChooser, morph::ui::testing::corpusCatalog())}};
        DocumentScreenHostOptions made;
        made.documents = [](std::string_view id) -> std::shared_ptr<Document const> {
            auto const found = documents.find(id);
            return found == documents.end() ? nullptr : found->second;
        };
        made.backend = &harness.backend;
        made.application = &harness.host;
        made.guard = std::move(guard);
        made.saveFailed = std::move(saveFailed);
        return made;
    }
};

/// The outcome of one `requestClose`, once it has been answered.
struct Outcome {
    std::optional<bool> closed;
    int calls = 0;

    [[nodiscard]] std::function<void(bool)> callback() {
        return [this](bool value) {
            closed = value;
            ++calls;
        };
    }
};

int count(std::vector<std::string> const& log, std::string_view entry) {
    return static_cast<int>(std::ranges::count(log, std::string{entry}));
}

}  // namespace

// Mutation: build title from the param instead of the expression (the rename does not reach it).
TEST_CASE("DocumentScreenHost mounts a screen whose title, dirty and identity follow the document", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto mounted = shell.mount("note", ParamMap{{"noteId", Value{std::int64_t{7}}}});
    REQUIRE(mounted.has_value());
    ScreenHandle& note = **mounted;
    harness.settle();
    CHECK(note.title().get() == "Draft");
    CHECK_FALSE(note.dirty().get());
    CHECK(note.identity().get() == Value{std::int64_t{7}});
    CHECK(DocumentScreenHost::rootOf(note) != nullptr);

    harness.backend.click(harness.byTestId("Button", "rename"));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();
    CHECK(note.title().get() == "Renamed");
    CHECK(note.dirty().get());

    CHECK(shell.identityOf("note", ParamMap{{"noteId", Value{std::int64_t{7}}}}) == "7");
    CHECK_FALSE(shell.identityOf("saving", ParamMap{}).has_value());  // reads state, not params
    CHECK_FALSE(shell.identityOf("nothing", ParamMap{}).has_value());

    auto const unknown = shell.mount("nothing", ParamMap{});
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().reason == "unknown screen");
    auto const refused = shell.mount("note", ParamMap{});
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().screenId == "note");
}

// Mutation: let identityKey answer a key for `null` (a screen without an identity would equal another).
TEST_CASE("identityKey is the canonical text identityOf answers, and null names no instance", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    ParamMap const params{{"noteId", Value{std::int64_t{7}}}};
    auto mounted = shell.mount("note", params);
    REQUIRE(mounted.has_value());
    harness.settle();
    std::optional<std::string> const key = morph::ui::identityKey((*mounted)->identity().peek());
    REQUIRE(key.has_value());
    CHECK(shell.identityOf("note", params) == key);
    CHECK_FALSE(morph::ui::identityKey(Value{}).has_value());

    auto const record = [](std::string_view json) {
        auto parsed = glz::read_json<morph::ui::Json>(json);
        REQUIRE(parsed.has_value());
        auto value = morph::ui::valueFromJson(*parsed);
        REQUIRE(value.has_value());
        return *value;
    };
    Value const first = record(R"({"lab":"north","id":7})");
    Value const second = record(R"({"id":7,"lab":"north"})");
    CHECK(morph::ui::identityKey(first) == morph::ui::identityKey(second));
    CHECK(morph::ui::identityKey(first) == R"({"id":7,"lab":"north"})");
    CHECK(morph::ui::sameIdentity(first, second));
    CHECK_FALSE(morph::ui::sameIdentity(first, record(R"({"id":8,"lab":"north"})")));
    CHECK_FALSE(morph::ui::sameIdentity(Value{}, Value{}));
    CHECK_FALSE(morph::ui::sameIdentity(first, Value{}));
}

// Mutation: call done inline (closed is set before the owner runs).
TEST_CASE("A clean screen closes at once, and done is posted, not called inside the request", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto note = std::move(*shell.mount("note", ParamMap{{"noteId", Value{std::int64_t{1}}}}));
    harness.settle();
    Outcome outcome;
    note->requestClose(outcome.callback());
    CHECK_FALSE(outcome.closed.has_value());
    harness.settle();
    CHECK(outcome.closed == true);
    CHECK(outcome.calls == 1);
    CHECK(DocumentScreenHost::rootOf(*note) == nullptr);
    CHECK(count(harness.host.log, "notify  unmounted") == 1);
    CHECK(note->title().get() == "Draft");  // the last value outlives the screen
    CHECK_FALSE(note->dirty().get());
}

// Mutation: close a dirty screen without asking the guard (guarded stays 0, and it closes).
TEST_CASE("A dirty screen without onClose is put to the host's guard", "[ui][host]") {
    for (bool const answer : {false, true}) {
        Harness harness;
        Shell shell{harness, answer};
        auto note = std::move(*shell.mount("note", ParamMap{{"noteId", Value{std::int64_t{1}}}}));
        harness.backend.click(harness.byTestId("Button", "edit"));
        harness.settle();
        Outcome outcome;
        note->requestClose(outcome.callback());
        harness.settle();
        CHECK(shell.guarded == 1);
        CHECK(outcome.closed == answer);
        CHECK((DocumentScreenHost::rootOf(*note) == nullptr) == answer);
    }

    Harness harness;
    Shell shell{harness, std::nullopt};  // no guard: a dirty screen stays open
    auto note = std::move(*shell.mount("note", ParamMap{{"noteId", Value{std::int64_t{1}}}}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();
    Outcome outcome;
    note->requestClose(outcome.callback());
    harness.settle();
    CHECK(outcome.closed == false);
    CHECK(DocumentScreenHost::rootOf(*note) != nullptr);
}

// Mutation: decide as soon as onClose's batch ends (the screen closes before the save has answered).
TEST_CASE("onClose's work is waited for, a second request joins the first, and cancelClose keeps it open",
          "[ui][host]") {
    for (bool const keep : {false, true}) {
        Harness harness;
        Shell shell{harness, std::nullopt};
        auto saving = std::move(*shell.mount("saving", ParamMap{}));
        if (keep) {
            harness.backend.click(harness.byTestId("Button", "keep"));
        }
        harness.settle();

        Outcome first;
        Outcome second;
        saving->requestClose(first.callback());
        saving->requestClose(second.callback());
        harness.settle();
        CHECK(count(harness.host.log, "notify  closing") == 1);  // one onClose for both requests
        REQUIRE(harness.dispatcher.calls.size() == 1);
        CHECK_FALSE(first.closed.has_value());  // the save is pending
        CHECK(DocumentScreenHost::rootOf(*saving) != nullptr);

        harness.reply(0, "{}");
        CHECK(first.closed == !keep);
        CHECK(second.closed == !keep);
        CHECK(first.calls == 1);
        CHECK(second.calls == 1);
        CHECK((DocumentScreenHost::rootOf(*saving) == nullptr) == !keep);
    }
}

// Mutation: take no count in runTransfer (the screen closes while the upload is in flight, and its save never runs).
TEST_CASE("onClose waits for an upload in flight and the save it hands over to", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto screen = std::move(*shell.mount("transferring", ParamMap{{"download", Value{false}}}));
    harness.settle();

    Outcome outcome;
    screen->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(harness.host.uploadDone);
    CHECK_FALSE(outcome.closed.has_value());  // the upload is in flight
    CHECK(DocumentScreenHost::rootOf(*screen) != nullptr);

    harness.host.uploadDone(Value{std::string{"ref-1"}});
    harness.settle();
    REQUIRE(harness.dispatcher.calls.size() == 1);
    CHECK(harness.dispatcher.calls.at(0).body == R"({"ref":"ref-1"})");
    CHECK_FALSE(outcome.closed.has_value());  // its save is in flight

    harness.reply(0, "{}");
    CHECK(outcome.closed == true);
    CHECK(DocumentScreenHost::rootOf(*screen) == nullptr);
}

// Mutation: take no count for a download (the screen closes while the download is in flight).
TEST_CASE("onClose waits for a download in flight", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto screen = std::move(*shell.mount("transferring", ParamMap{{"download", Value{true}}}));
    harness.settle();

    Outcome outcome;
    screen->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(harness.host.downloadDone);
    CHECK_FALSE(outcome.closed.has_value());

    harness.host.downloadDone(Value{std::string{"/home/a.csv"}});
    harness.settle();
    CHECK(outcome.closed == true);
}

/// The host's side of the three-choice guard: it records each ask and whether save was offered, and answers with a
/// scripted choice.
struct Prompt {
    CloseChoice choice = CloseChoice::Cancel;
    std::vector<bool> offeredSave;
    int failures = 0;

    [[nodiscard]] CloseGuard guard() {
        return [this](ScreenHandle& screen, std::function<void(CloseChoice)> const& choose) {
            offeredSave.push_back(screen.canSave());
            choose(choice);
        };
    }

    [[nodiscard]] std::function<void(ScreenHandle&)> failed() {
        return [this](ScreenHandle&) { ++failures; };
    }
};

// Mutation: canSave answers true for every document screen (note offers save).
TEST_CASE("Save is offered only to a screen that declares onSave", "[ui][host][guard]") {
    Harness harness;
    Prompt prompt;
    Shell shell{harness, prompt.guard(), prompt.failed()};
    auto draft = std::move(*shell.mount("draft", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();
    auto note = std::move(*shell.mount("note", ParamMap{{"noteId", Value{std::int64_t{1}}}}));
    harness.settle();
    CHECK(draft->canSave());
    CHECK_FALSE(note->canSave());
    REQUIRE(draft->dirty().get());
    Outcome outcome;
    draft->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(prompt.offeredSave.size() == 1);
    CHECK(prompt.offeredSave.front());
}

// Mutation: answer the save as soon as onSave's batch ends (the screen closes before the save has answered).
TEST_CASE("Save and close runs onSave, waits for it, and closes the screen it left clean", "[ui][host][guard]") {
    Harness harness;
    Prompt prompt{.choice = CloseChoice::Save};
    Shell shell{harness, prompt.guard(), prompt.failed()};
    auto draft = std::move(*shell.mount("draft", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();

    Outcome outcome;
    draft->requestClose(outcome.callback());
    harness.settle();
    CHECK(count(harness.host.log, "notify  saving") == 1);
    REQUIRE(harness.dispatcher.calls.size() == 1);
    CHECK_FALSE(outcome.closed.has_value());  // the save is pending
    CHECK(DocumentScreenHost::rootOf(*draft) != nullptr);

    harness.reply(0, "{}");
    CHECK(outcome.closed == true);
    CHECK(outcome.calls == 1);
    CHECK(prompt.failures == 0);
    CHECK(DocumentScreenHost::rootOf(*draft) == nullptr);
}

// Mutation: close after a save without reading dirty (the failed save closes the screen).
TEST_CASE("A save that leaves the screen dirty keeps it open and is reported", "[ui][host][guard]") {
    Harness harness;
    Prompt prompt{.choice = CloseChoice::Save};
    Shell shell{harness, prompt.guard(), prompt.failed()};
    auto draft = std::move(*shell.mount("draft", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();

    Outcome outcome;
    draft->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(harness.dispatcher.calls.size() == 1);
    harness.fail(0);
    CHECK(outcome.closed == false);
    CHECK(prompt.failures == 1);
    CHECK(draft->dirty().get());
    CHECK(DocumentScreenHost::rootOf(*draft) != nullptr);
}

// Mutation: take no count for an upload (the save is judged while the upload is in flight, and reported as failed).
TEST_CASE("Save and close waits for onSave's upload and its save before judging dirty", "[ui][host][guard]") {
    Harness harness;
    Prompt prompt{.choice = CloseChoice::Save};
    Shell shell{harness, prompt.guard(), prompt.failed()};
    auto draft = std::move(*shell.mount("uploadDraft", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();

    Outcome outcome;
    draft->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(harness.host.uploadDone);
    CHECK_FALSE(outcome.closed.has_value());
    CHECK(prompt.failures == 0);

    harness.host.uploadDone(Value{std::string{"ref-1"}});
    harness.settle();
    REQUIRE(harness.dispatcher.calls.size() == 1);
    CHECK_FALSE(outcome.closed.has_value());
    CHECK(prompt.failures == 0);

    harness.reply(0, "{}");
    CHECK(outcome.closed == true);
    CHECK(prompt.failures == 0);
    CHECK(DocumentScreenHost::rootOf(*draft) == nullptr);
}

// Mutation: run onSave for every choice (discard logs saving and calls the model).
TEST_CASE("Discard closes without saving, cancel keeps the screen, and save without onSave keeps it",
          "[ui][host][guard]") {
    for (CloseChoice const choice : {CloseChoice::Discard, CloseChoice::Cancel}) {
        Harness harness;
        Prompt prompt{.choice = choice};
        Shell shell{harness, prompt.guard(), prompt.failed()};
        auto draft = std::move(*shell.mount("draft", ParamMap{}));
        harness.backend.click(harness.byTestId("Button", "edit"));
        harness.settle();
        Outcome outcome;
        draft->requestClose(outcome.callback());
        harness.settle();
        bool const discard = choice == CloseChoice::Discard;
        CHECK(outcome.closed == discard);
        CHECK(count(harness.host.log, "notify  saving") == 0);
        CHECK(harness.dispatcher.calls.empty());
        CHECK((DocumentScreenHost::rootOf(*draft) == nullptr) == discard);
    }

    Harness harness;
    Prompt prompt{.choice = CloseChoice::Save};
    Shell shell{harness, prompt.guard(), prompt.failed()};
    auto note = std::move(*shell.mount("note", ParamMap{{"noteId", Value{std::int64_t{1}}}}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();
    Outcome outcome;
    note->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(prompt.offeredSave == std::vector<bool>{false});
    CHECK(outcome.closed == false);
    CHECK(prompt.failures == 0);
    CHECK(DocumentScreenHost::rootOf(*note) != nullptr);
}

// Mutation: carry the choice out through the ScreenHandle the guard was given (a use after free under ASan, and the
// closed request is answered twice).
TEST_CASE("A guard that answers after its screen's handle is gone does nothing", "[ui][host][guard]") {
    Harness harness;
    std::function<void(CloseChoice)> later;
    Shell shell{harness, [&later](ScreenHandle&, std::function<void(CloseChoice)> const& choose) { later = choose; },
                [](ScreenHandle&) { FAIL("a save that never ran cannot fail"); }};
    auto draft = std::move(*shell.mount("draft", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();
    Outcome outcome;
    draft->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(later);
    draft.reset();  // the shell quits: the handle closes its screen and answers the request
    harness.settle();
    CHECK(outcome.closed == true);
    later(CloseChoice::Save);
    harness.settle();
    CHECK(outcome.calls == 1);
    CHECK(harness.dispatcher.calls.empty());
    CHECK(count(harness.host.log, "notify  saving") == 0);
}

// Mutation: run onSave again for a save that joins one in progress (saving is logged twice).
TEST_CASE("A second save joins the first, and a save its screen outlives is never answered", "[ui][host][guard]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto draft = std::move(*shell.mount("draft", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();

    Outcome first;
    Outcome second;
    draft->save(first.callback());
    draft->save(second.callback());
    harness.settle();
    CHECK(count(harness.host.log, "notify  saving") == 1);
    REQUIRE(harness.dispatcher.calls.size() == 1);
    harness.reply(0, "{}");
    CHECK(first.closed == true);  // `closed` holds the save's answer: clean
    CHECK(second.closed == true);
    CHECK(first.calls == 1);
    CHECK(DocumentScreenHost::rootOf(*draft) != nullptr);  // a save alone never closes

    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();
    Outcome orphan;
    draft->save(orphan.callback());
    harness.settle();
    draft->forceClose();
    harness.settle();
    CHECK(orphan.calls == 0);

    Outcome refused;
    draft->save(refused.callback());  // closed: it cannot save
    CHECK(refused.closed == false);
}

// Mutation: run onClose from forceClose (closing is logged).
TEST_CASE("forceClose skips onClose and answers a pending request", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto saving = std::move(*shell.mount("saving", ParamMap{}));
    harness.settle();
    saving->forceClose();
    harness.settle();
    CHECK(count(harness.host.log, "notify  closing") == 0);
    CHECK(DocumentScreenHost::rootOf(*saving) == nullptr);

    auto again = std::move(*shell.mount("saving", ParamMap{}));
    harness.settle();
    Outcome outcome;
    again->requestClose(outcome.callback());
    harness.settle();
    CHECK_FALSE(outcome.closed.has_value());
    again->forceClose();
    harness.settle();
    CHECK(outcome.closed == true);
    CHECK(outcome.calls == 1);

    Outcome late;  // a request on a closed screen is answered `closed`
    again->requestClose(late.callback());
    harness.settle();
    CHECK(late.closed == true);
}

// Mutation: drop the call to onNavigate (navigated stays empty).
TEST_CASE("A document's navigate reaches the host's onNavigate with its params", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto const note = std::move(*shell.mount("note", ParamMap{{"noteId", Value{std::int64_t{1}}}}));
    harness.backend.click(harness.byTestId("Button", "go"));
    harness.settle();
    REQUIRE(shell.navigated.size() == 1);
    CHECK(shell.navigated[0].first == "note");
    CHECK(shell.navigated[0].second == ParamMap{{"noteId", Value{std::int64_t{8}}}});
}

// Mutation: leave the call unanswered when the callee closes another way (picked stays "none" after the platform
// close).
TEST_CASE("A screen opened as a dialog answers its opener once, by return, close: self or the platform",
          "[ui][host]") {
    enum class Ending : std::uint8_t { Return, CloseSelf, Platform };
    for (Ending const ending : {Ending::Return, Ending::CloseSelf, Ending::Platform}) {
        Harness harness;
        Shell shell{harness, std::nullopt};
        auto opener = std::move(*shell.mount("opener", ParamMap{}));
        harness.backend.click(harness.byTestId("Button", "pick"));
        harness.settle();
        REQUIRE(shell.navigated.size() == 1);
        CHECK(shell.as == std::vector<std::string>{"dialog"});

        // The host shows the chooser however it likes; mounting it with the navigated params ties it to the call.
        auto chooser = std::move(*shell.mount(shell.navigated[0].first, shell.navigated[0].second));
        harness.settle();
        switch (ending) {
            case Ending::Return:
                harness.backend.click(harness.byTestId("Button", "choose"));
                break;
            case Ending::CloseSelf:
                harness.backend.click(harness.byTestId("Button", "dismiss"));
                break;
            case Ending::Platform:
            default:
                chooser->forceClose();
                break;
        }
        harness.settle();
        CHECK(opener->title().get() == (ending == Ending::Return ? "apple" : "cancelled"));
        CHECK(DocumentScreenHost::rootOf(*chooser) == nullptr);
        CHECK(shell.closedThemselves == (ending == Ending::Platform ? 0 : 1));

        chooser.reset();  // answered already: destroying the handle answers nothing twice
        harness.settle();
        CHECK(opener->title().get() == (ending == Ending::Return ? "apple" : "cancelled"));
    }
}

// Mutation: drop DocumentScreenHost's uploadFor (the application is asked to upload without the mutation's model and
// action, which the server authorises the upload as).
TEST_CASE("A document's upload reaches the application with the mutation it is for", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto const saving = std::move(*shell.mount("saving", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "upload"));
    harness.settle();
    CHECK(count(harness.host.log, "uploadFor Lims_SampleModel Lims_Attach") == 1);
}

// Mutation: mount every screen as a backend root (the root is not the page's child).
TEST_CASE("mountInto puts the screen's root in the shell's container, and rootOf finds it", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    std::unique_ptr<morph::ui::SlotWidget> const page = harness.backend.createSlot(nullptr);
    auto mounted = shell.mountInto("note", ParamMap{{"noteId", Value{std::int64_t{3}}}}, *page);
    REQUIRE(mounted.has_value());
    harness.settle();
    morph::ui::Widget const* const root = DocumentScreenHost::rootOf(**mounted);
    REQUIRE(root != nullptr);
    CHECK(harness.backend.children(harness.backend.idOf(*page)) == std::vector<int>{harness.backend.idOf(*root)});
    CHECK((*mounted)->title().get() == "Draft");

    // A refused mount leaves the container as it was.
    auto refused = shell.mountInto("nothing", ParamMap{}, *page);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().reason == "unknown screen");
    CHECK(harness.backend.children(harness.backend.idOf(*page)).size() == 1);
}

namespace {

/// A screen with one button per command DocumentScreenHost hands to the application, and a customization point.
constexpr std::string_view kRelay = R"({
  "vocab": "ui/1", "id": "relay",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} } } },
  "customize": { "density": { "kind": "choice", "options": [ "comfortable", "compact" ], "default": "comfortable" } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "host", "label": "host", "onClick": [ { "host": "beep" } ] },
    { "kind": "button", "testId": "switch", "label": "switch", "onClick": [ { "switchBackend": "staging" } ] },
    { "kind": "button", "testId": "reset", "label": "reset", "onClick": [ { "resetPrefs": "all" } ] },
    { "kind": "button", "testId": "locale", "label": "locale", "onClick": [ { "setLocale": "de" } ] },
    { "kind": "button", "testId": "signout", "label": "signout", "onClick": [ { "signOut": true } ] },
    { "kind": "button", "testId": "app", "label": "app", "onClick": [ { "set": "app.banner", "value": "hey" } ] },
    { "kind": "button", "testId": "route", "label": "route", "onClick": [ { "navigate": { "route": "/note/1" } } ] },
    { "kind": "button", "testId": "self", "label": "self", "onClick": [ { "close": "self" } ] },
    { "kind": "button", "testId": "save", "label": "save", "onClick": [ { "run": "save" } ] },
    { "kind": "button", "testId": "download", "label": "download",
      "onClick": [ { "download": "ref-1", "save": "dialog", "name": "a.csv" } ] },
    { "kind": "customize", "testId": "density", "point": "density" } ] } })";

/// Identities that read something other than the params, or read the params in ways `identityOf` must follow.
constexpr std::string_view kIdNested = R"({ "vocab": "ui/1", "id": "idNested", "params": { "filter": "record" },
  "identity": { "ref": "filter.kind" }, "view": { "kind": "text", "text": "x" } })";
constexpr std::string_view kIdFormat = R"({ "vocab": "ui/1", "id": "idFormat", "params": { "n": "int" },
  "identity": { "fn": "format", "args": [ "note {0}", { "ref": "n" } ] }, "view": { "kind": "text", "text": "x" } })";
constexpr std::string_view kIdPref = R"({ "vocab": "ui/1", "id": "idPref",
  "customize": { "density": { "kind": "choice", "options": [ "a", "b" ], "default": "a" } },
  "identity": { "pref": "density" }, "view": { "kind": "text", "text": "x" } })";
constexpr std::string_view kIdCan = R"({ "vocab": "ui/1", "id": "idCan",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} } } },
  "identity": { "can": "save" }, "view": { "kind": "text", "text": "x" } })";
constexpr std::string_view kIdEnv = R"({ "vocab": "ui/1", "id": "idEnv",
  "identity": { "env": "locale" }, "view": { "kind": "text", "text": "x" } })";
constexpr std::string_view kIdBadLogic = R"({ "vocab": "ui/1", "id": "idBadLogic", "params": { "v": "any" },
  "identity": { "fn": "and", "args": [ { "ref": "v" }, true ] }, "view": { "kind": "text", "text": "x" } })";

/// A screen that saves bytes it holds.
constexpr std::string_view kInlineSave = R"({ "vocab": "ui/1", "id": "inlineSave", "view": { "kind": "button",
  "testId": "bytes", "label": "bytes",
  "onClick": [ { "download": "eHk=", "from": "bytes", "save": "dialog", "name": "a.bin" } ] } })";

/// A host over these documents with an optional application, collecting diagnostics, and keeping the default
/// `onScreenClosed`.
class RelayHost final : public DocumentScreenHost {
public:
    RelayHost(Harness& harness, bool withApplication)
        : DocumentScreenHost{harness.session, harness.dispatcher, options(harness, withApplication, this)} {}

    using DocumentScreenHost::onNavigate;
    void onNavigate(std::string_view screenId, ParamMap const& params) override {
        navigated.emplace_back(std::string{screenId}, params);
    }

    std::vector<std::pair<std::string, ParamMap>> navigated;
    std::vector<std::string> diagnostics;

private:
    static DocumentScreenHostOptions options(Harness& harness, bool withApplication, RelayHost* self) {
        static std::map<std::string, std::shared_ptr<Document const>, std::less<>> const documents{
            {"relay", loadOrFail(kRelay, morph::ui::testing::corpusCatalog())},
            {"note", loadOrFail(kNote, morph::ui::testing::corpusCatalog())},
            {"inlineSave", loadOrFail(kInlineSave, morph::ui::testing::corpusCatalog())},
            {"idNested", loadOrFail(kIdNested, morph::ui::testing::corpusCatalog())},
            {"idFormat", loadOrFail(kIdFormat, morph::ui::testing::corpusCatalog())},
            {"idPref", loadOrFail(kIdPref, morph::ui::testing::corpusCatalog())},
            {"idCan", loadOrFail(kIdCan, morph::ui::testing::corpusCatalog())},
            {"idEnv", loadOrFail(kIdEnv, morph::ui::testing::corpusCatalog())},
            {"idBadLogic", loadOrFail(kIdBadLogic, morph::ui::testing::corpusCatalog())},
            {"opener", loadOrFail(kOpener, morph::ui::testing::corpusCatalog())},
            {"chooser", loadOrFail(kChooser, morph::ui::testing::corpusCatalog())}};
        DocumentScreenHostOptions made;
        made.documents = [](std::string_view id) -> std::shared_ptr<Document const> {
            auto const found = documents.find(id);
            return found == documents.end() ? nullptr : found->second;
        };
        made.backend = &harness.backend;
        made.application = withApplication ? &harness.host : nullptr;
        made.diagnostics = [self](morph::ui::Refusal const& refusal) { self->diagnostics.push_back(refusal.reason); };
        return made;
    }
};

/// A host screen that implements nothing but the required parts of the handle.
class BareHandle final : public ScreenHandle {
public:
    [[nodiscard]] morph::reactive::Computed<std::string> const& title() const override { return _title; }
    [[nodiscard]] morph::reactive::Computed<bool> const& dirty() const override { return _dirty; }
    [[nodiscard]] morph::reactive::Computed<Value> const& identity() const override { return _identity; }
    void requestClose(std::function<void(bool)> done) override { done(true); }
    void forceClose() override {}

    explicit BareHandle(morph::reactive::Runtime& runtime)
        : _title{runtime, [] { return std::string{"bare"}; }},
          _dirty{runtime, [] { return false; }},
          _identity{runtime, [] { return Value{}; }} {}

private:
    morph::reactive::Computed<std::string> _title;
    morph::reactive::Computed<bool> _dirty;
    morph::reactive::Computed<Value> _identity;
};

void clickEach(Harness& harness, std::initializer_list<std::string_view> testIds) {
    for (std::string_view const testId : testIds) {
        harness.backend.click(harness.byTestId("Button", testId));
        harness.settle();
    }
}

}  // namespace

// Mutation: drop any one forward to the application (its log line is missing).
TEST_CASE("DocumentScreenHost hands every command but navigate-to-a-screen to the application", "[ui][host]") {
    Harness harness;
    harness.host.commands = {"beep"};
    harness.host.backends = {"staging"};
    RelayHost host{harness, true};
    auto const relay = std::move(*host.mount("relay", ParamMap{}));
    harness.settle();
    clickEach(harness, {"host", "switch", "reset", "locale", "signout", "app", "route", "self", "download"});
    harness.backend.choose(harness.byTestId("Select", "density"), morph::ui::Key{std::string{"compact"}});
    harness.settle();
    clickEach(harness, {"save"});
    harness.fail(harness.dispatcher.last("Lims_Attach"), "denied");

    CHECK(count(harness.host.log, "host beep null") == 1);
    CHECK(count(harness.host.log, "switchBackend staging") == 1);
    CHECK(count(harness.host.log, "resetPrefs relay all") == 1);
    CHECK(count(harness.host.log, "setLocale de") == 1);
    CHECK(count(harness.host.log, "signOut") == 1);
    CHECK(count(harness.host.log, R"(app banner "hey")") == 1);
    CHECK(count(harness.host.log, "close relay") == 1);
    CHECK(count(harness.host.log, R"(pref relay density "compact")") == 1);
    CHECK(std::ranges::count_if(harness.host.log,
                                [](std::string const& line) { return line.starts_with("navigate  as "); }) == 1);
    CHECK(std::ranges::count_if(harness.host.log, [](std::string const& line) {
              return line.starts_with(R"(download "ref-1" dialog)");
          }) == 1);
    CHECK(harness.host.stale == 1);
    // A route is the application's to resolve; the host's own onNavigate hears only screen ids.
    CHECK(host.navigated.empty());
    CHECK(host.diagnostics == std::vector<std::string>{});
}

// Mutation: answer an application's refusal as success (no diagnostic is reported).
TEST_CASE("DocumentScreenHost reports the application's refusal of a command", "[ui][host]") {
    Harness harness;
    harness.host.refuseAll = true;
    harness.host.refuseTransfers = true;
    RelayHost host{harness, true};
    auto const relay = std::move(*host.mount("relay", ParamMap{}));
    harness.settle();
    clickEach(harness, {"host", "switch", "app", "route", "self", "download"});
    CHECK(host.diagnostics.size() == 6);
    CHECK(harness.host.log.size() == 6);
}

// Mutation: answer `true` for a command when no application is given (no diagnostic is reported).
TEST_CASE("DocumentScreenHost without an application answers every application command not supported", "[ui][host]") {
    Harness harness;
    RelayHost host{harness, false};
    auto const relay = std::move(*host.mount("relay", ParamMap{}));
    harness.settle();
    clickEach(harness, {"host", "switch", "app", "route", "self", "download"});
    CHECK(host.diagnostics.size() == 6);
    // The commands with no answer of their own are dropped without a diagnostic.
    clickEach(harness, {"reset", "locale", "signout"});
    harness.backend.choose(harness.byTestId("Select", "density"), morph::ui::Key{std::string{"compact"}});
    harness.settle();
    clickEach(harness, {"save"});
    harness.fail(harness.dispatcher.last("Lims_Attach"), "denied");
    CHECK(host.diagnostics.size() == 6);
    CHECK(harness.host.log.empty());
    CHECK(harness.host.stale == 0);
    CHECK(relay->title().get().empty());
}

// Mutation: let identityOf evaluate an expression that reads anything but the params (it returns a value instead of
// nothing).
TEST_CASE("identityOf answers only for an identity computed from the params alone", "[ui][host]") {
    Harness harness;
    RelayHost host{harness, true};
    morph::ui::ValueRecord filter;
    filter.insert_or_assign("kind", Value{"open"});
    CHECK(host.identityOf("idNested", ParamMap{{"filter", Value{filter}}}) == R"("open")");
    // A path through a param that has no such member is null, which is no identity.
    CHECK_FALSE(host.identityOf("idNested", ParamMap{{"filter", Value{"flat"}}}).has_value());
    CHECK_FALSE(host.identityOf("idNested", ParamMap{{"filter", Value{morph::ui::ValueRecord{}}}}).has_value());
    CHECK(host.identityOf("idFormat", ParamMap{{"n", Value{std::int64_t{4}}}}).value_or("<none>") == R"("note 4")");
    CHECK_FALSE(host.identityOf("idPref", ParamMap{}).has_value());
    CHECK_FALSE(host.identityOf("idCan", ParamMap{}).has_value());
    CHECK_FALSE(host.identityOf("idEnv", ParamMap{}).has_value());
    CHECK_FALSE(host.identityOf("idBadLogic", ParamMap{{"v", Value{std::int64_t{1}}}}).has_value());
    CHECK(host.identityOf("idBadLogic", ParamMap{{"v", Value{true}}}) == "true");
}

// Mutation: let a DocumentScreenHost be made without a document lookup or a backend (no exception).
TEST_CASE("DocumentScreenHost refuses to be made without documents or a backend", "[ui][host]") {
    Harness harness;
    DocumentScreenHostOptions noDocuments;
    noDocuments.backend = &harness.backend;
    struct Plain final : DocumentScreenHost {
        using DocumentScreenHost::DocumentScreenHost;
        using DocumentScreenHost::onNavigate;
        void onNavigate(std::string_view, ParamMap const&) override {}
    };
    CHECK_THROWS_AS((Plain{harness.session, harness.dispatcher, noDocuments}), std::invalid_argument);
    DocumentScreenHostOptions noBackend;
    noBackend.documents = [](std::string_view) { return std::shared_ptr<Document const>{}; };
    CHECK_THROWS_AS((Plain{harness.session, harness.dispatcher, noBackend}), std::invalid_argument);
}

// Mutation: have the default ScreenHandle claim it can save, or answer a save with `true`.
TEST_CASE("A host screen's handle cannot save unless it says so, and answers a save at once with false",
          "[ui][host]") {
    Harness harness;
    BareHandle handle{harness.runtime};
    CHECK_FALSE(handle.canSave());
    std::optional<bool> clean;
    handle.save([&](bool value) { clean = value; });
    CHECK(clean == false);
    handle.save({});  // no callback is not called
    // A foreign handle has no root, no inspector, and is not remounted.
    RelayHost host{harness, true};
    CHECK(DocumentScreenHost::rootOf(handle) == nullptr);
    CHECK_FALSE(DocumentScreenHost::inspector(handle).has_value());
    auto const remounted = host.remount(handle, loadOrFail(kNote, morph::ui::testing::corpusCatalog()));
    REQUIRE_FALSE(remounted.has_value());
    CHECK(remounted.error().reason == "not a document screen of this host");
    CHECK(remounted.error().screenId == "note");
    auto const noDocument = host.remount(handle, nullptr);
    REQUIRE_FALSE(noDocument.has_value());
    CHECK(noDocument.error().screenId.empty());
}

// Mutation: hand out an inspector over a closed screen (it reads a destroyed screen).
TEST_CASE("The inspector of a mounted screen is there until the screen closes", "[ui][host]") {
    Harness harness;
    RelayHost host{harness, true};
    auto note = std::move(*host.mount("note", ParamMap{{"noteId", Value{std::int64_t{2}}}}));
    harness.settle();
    CHECK(DocumentScreenHost::inspector(*note).has_value());
    note->forceClose();
    harness.settle();
    CHECK_FALSE(DocumentScreenHost::inspector(*note).has_value());
}

// Mutation: skip the opener's answer when the host keeps the default onScreenClosed (the title stays "none").
TEST_CASE("A dialog answers its opener under a host that ignores screens closing themselves", "[ui][host]") {
    Harness harness;
    RelayHost host{harness, true};
    auto const opener = std::move(*host.mount("opener", ParamMap{}));
    harness.settle();
    harness.backend.click(harness.byTestId("Button", "pick"));
    harness.settle();
    REQUIRE(host.navigated.size() == 1);
    auto chooser = std::move(*host.mount(host.navigated.front().first, host.navigated.front().second));
    harness.settle();
    harness.backend.click(harness.byTestId("Button", "choose"));
    harness.settle();
    CHECK(opener->title().get() == "apple");
    CHECK(DocumentScreenHost::rootOf(*chooser) == nullptr);
}

// Mutation: leave the unclaimed calls in place (the opener's title stays "none").
TEST_CASE("cancelUnclaimedCalls answers every call no mount adopted with a cancel, once", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto opener = std::move(*shell.mount("opener", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "pick"));
    harness.settle();
    REQUIRE(shell.navigated.size() == 1);
    CHECK(opener->title().get() == "none");
    shell.cancelUnclaimedCalls();
    harness.settle();
    CHECK(opener->title().get() == "cancelled");
    // The chooser mounted now adopts no call: its answer reaches nobody.
    auto const chooser = std::move(*shell.mount(shell.navigated[0].first, shell.navigated[0].second));
    harness.settle();
    harness.backend.click(harness.byTestId("Button", "choose"));
    harness.settle();
    CHECK(opener->title().get() == "cancelled");
}

// Mutation: settle the oldest call whatever its params (the call for `from: opener` is cancelled by the first
// settleCall).
TEST_CASE("settleCall cancels the call of the screen and params it names, and no other", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto opener = std::move(*shell.mount("opener", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "pick"));
    harness.settle();
    REQUIRE(shell.navigated.size() == 1);
    shell.settleCall("chooser", ParamMap{{"from", Value{std::string{"elsewhere"}}}});
    shell.settleCall("note", shell.navigated[0].second);
    harness.settle();
    CHECK(opener->title().get() == "none");
    shell.settleCall("chooser", shell.navigated[0].second);
    harness.settle();
    CHECK(opener->title().get() == "cancelled");
}

// Mutation: mount a null app document (the host dereferences it).
TEST_CASE("DocumentScreenHost::mountApp refuses no document and a document that is not the app's", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto const none = shell.mountApp(nullptr);
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().screenId == "app");
    CHECK(none.error().reason == "no app document");
    auto const note = shell.mountApp(loadOrFail(kNote, morph::ui::testing::corpusCatalog()));
    REQUIRE_FALSE(note.has_value());
    CHECK(note.error().screenId == "note");
    CHECK(note.error().reason.contains("the app document's id is `app`"));
}

// Mutation: read the view's root only (the first check fails: a switch has no flag), or stop at the first case instead
// of the one shown (the width change is not followed), or enter a case of two nodes.
TEST_CASE("A screen's head reads pageEdge through the switch it is rooted in, and follows the case shown",
          "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto mounted = shell.mount("edged", ParamMap{});
    REQUIRE(mounted.has_value());
    ScreenHandle& screen = **mounted;
    harness.settle();
    morph::ui::ScreenHead const* const head = screen.head();
    REQUIRE(head != nullptr);
    REQUIRE(head->pageEdge() != nullptr);
    CHECK(head->pageEdge()->get());

    // A case that is not pinned.
    harness.backend.click(harness.byTestId("Button", "medium"));
    harness.settle();
    CHECK_FALSE(head->pageEdge()->get());
}

TEST_CASE("A screen's head answers false for a switch case of two nodes, and true for the default", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto mounted = shell.mount("edged", ParamMap{});
    REQUIRE(mounted.has_value());
    ScreenHandle& screen = **mounted;
    harness.settle();
    morph::ui::ScreenHead const* const head = screen.head();
    REQUIRE(head != nullptr);
    std::string const press = GENERATE(as<std::string>{}, "narrow", "other");
    harness.backend.click(harness.byTestId("Button", press));
    harness.settle();
    CHECK(head->pageEdge()->get() == (press == "other"));
}

// Mutation: answer `true` without handing the file to the application, or hand it over when none is given.
TEST_CASE("DocumentScreenHost hands an inline file to the application, and refuses it without one", "[ui][host]") {
    Harness withApp;
    RelayHost relayed{withApp, true};
    auto const relay = std::move(*relayed.mount("inlineSave", ParamMap{}));
    withApp.settle();
    clickEach(withApp, {"bytes"});
    REQUIRE(withApp.host.saved.size() == 1);
    CHECK(withApp.host.saved.front().bytes == "xy");
    CHECK(count(withApp.host.log, "saveFile a.bin dialog") == 1);
    CHECK(relayed.diagnostics.empty());

    Harness without;
    RelayHost alone{without, false};
    auto const bare = std::move(*alone.mount("inlineSave", ParamMap{}));
    without.settle();
    clickEach(without, {"bytes"});
    CHECK(without.host.saved.empty());
    REQUIRE(alone.diagnostics.size() == 1);
    CHECK(alone.diagnostics.front() == "`download` is not supported by the host");
}

// Mutation: answer a route for a screen the host has no document for.
TEST_CASE("routeOf names a known screen's route, and refuses an unknown screen with its id", "[ui][host]") {
    Harness harness;
    Shell const shell{harness, std::nullopt};
    auto const known = shell.routeOf("note", ParamMap{{"noteId", Value{std::int64_t{7}}}});
    REQUIRE(known.has_value());
    CHECK(known->contains("note"));
    auto const unknown = shell.routeOf("nothing", ParamMap{});
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error() == "unknown screen `nothing`");
}

// Mutation: answer the newest open call of the screen's id (the second chooser's opener gets the first one's answer).
TEST_CASE("Of two open instances of a screen, the one that returns answers its own call and closes", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto firstOpener = std::move(*shell.mount("opener", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "pick"));
    harness.settle();
    auto firstChooser = std::move(*shell.mount(shell.navigated.at(0).first, shell.navigated.at(0).second));
    harness.settle();
    int const chooseFirst = harness.byTestId("Button", "choose");
    auto secondOpener = std::move(*shell.mount("opener", ParamMap{}));
    std::vector<int> picks;
    for (int const button : harness.backend.all("Button")) {
        if (harness.backend.prop(button, "testId") == "pick") {
            picks.push_back(button);
        }
    }
    REQUIRE(picks.size() == 2);
    harness.backend.click(picks.back());
    harness.settle();
    REQUIRE(shell.navigated.size() == 2);
    auto secondChooser = std::move(*shell.mount(shell.navigated.at(1).first, shell.navigated.at(1).second));
    harness.settle();
    harness.backend.click(chooseFirst);
    harness.settle();
    CHECK(firstOpener->title().get() == "apple");
    CHECK(secondOpener->title().get() == "none");
    CHECK(DocumentScreenHost::rootOf(*firstChooser) == nullptr);
    CHECK(DocumentScreenHost::rootOf(*secondChooser) != nullptr);
}

// Mutation: close through the handle or the list entry read after the answer (AddressSanitizer reports the freed one;
// without it the second question closes in place of the first).
TEST_CASE("A result that opens the next question at once closes the screen that gave it", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    std::vector<std::unique_ptr<ScreenHandle>> shown;
    bool replaces = false;
    SECTION("beside the first") {}
    SECTION("in place of the first") { replaces = true; }
    shell.onAsked = [&] {
        auto mounted = shell.mount(shell.navigated.back().first, shell.navigated.back().second);
        REQUIRE(mounted.has_value());
        if (replaces) {
            shown.clear();
        }
        shown.push_back(std::move(*mounted));
    };
    auto const opener = std::move(*shell.mount("chain", ParamMap{}));
    harness.settle();
    harness.backend.click(harness.byTestId("Button", "ask"));
    harness.settle();
    REQUIRE(shell.navigated.size() == 1);
    harness.backend.click(harness.byTestId("Button", "choose"));
    harness.settle();
    REQUIRE(shell.navigated.size() == 2);
    ScreenHandle const& second = *shown.back();
    REQUIRE(DocumentScreenHost::rootOf(second) != nullptr);
    if (!replaces) {
        CHECK(DocumentScreenHost::rootOf(*shown.front()) == nullptr);
    }
    harness.backend.click(harness.byTestId("Button", "choose"));
    harness.settle();
    CHECK(opener->title().get() == "apple");
    CHECK(DocumentScreenHost::rootOf(second) == nullptr);
}

// Mutation: a return before the mount has adopted the call taken for one nobody asked for (the opener waits for ever
// and the screen stays open).
TEST_CASE("A screen that returns from its onMount answers its opener and closes", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto const opener = std::move(*shell.mount("asker", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "ask"));
    harness.settle();
    REQUIRE(shell.navigated.size() == 1);
    auto const known = std::move(*shell.mount(shell.navigated.front().first, shell.navigated.front().second));
    harness.settle();
    CHECK(opener->title().get() == "kiwi");
    CHECK(DocumentScreenHost::rootOf(*known) == nullptr);
    CHECK(shell.closedThemselves == 1);
}

// Mutation: a guard or a `saveFailed` called with nothing around it (the close it was asked for is never answered, and
// every later one joins it).
TEST_CASE("A close guard or a saveFailed that throws keeps the screen open and closable", "[ui][host][guard]") {
    Harness harness;
    int guarded = 0;
    CloseChoice choice = CloseChoice::Discard;
    bool throws = true;
    Shell shell{harness,
                [&](ScreenHandle&, std::function<void(CloseChoice)> const& choose) {
                    ++guarded;
                    if (throws) {
                        throw std::runtime_error{"the question could not be shown"};
                    }
                    choose(choice);
                },
                [](ScreenHandle&) { throw std::runtime_error{"the notice could not be shown"}; }};
    auto const draft = std::move(*shell.mount("draft", ParamMap{}));
    harness.backend.click(harness.byTestId("Button", "edit"));
    harness.settle();
    Outcome first;
    draft->requestClose(first.callback());
    harness.settle();
    CHECK(first.closed == false);
    CHECK(first.calls == 1);
    // The save fails, and so does telling of it.
    throws = false;
    choice = CloseChoice::Save;
    Outcome second;
    draft->requestClose(second.callback());
    harness.settle();
    harness.fail(harness.dispatcher.last("Lims_Attach"));
    harness.settle();
    CHECK(second.closed == false);
    choice = CloseChoice::Discard;
    Outcome third;
    draft->requestClose(third.callback());
    harness.settle();
    CHECK(third.closed == true);
    CHECK(guarded == 3);
}

// Mutation: answer the call and close at once when a drafted screen returns (the draft is gone and nobody was asked).
TEST_CASE("A return from a screen that shows a draft asks the close guard first", "[ui][host][guard]") {
    for (bool const discard : {false, true}) {
        Harness harness;
        Shell shell{harness, discard};
        auto const opener = std::move(*shell.mount("opener", ParamMap{}));
        harness.settle();
        harness.backend.click(harness.byTestId("Button", "pick"));
        harness.settle();
        REQUIRE(shell.navigated.size() == 1);
        auto const chooser = std::move(*shell.mount(shell.navigated[0].first, shell.navigated[0].second));
        harness.settle();
        REQUIRE(
            shell.mountDraft(*chooser, loadOrFail(kChooserDraft, morph::ui::testing::corpusCatalog())).has_value());
        harness.settle();
        harness.backend.click(harness.byTestId("Button", "drafted"));
        harness.settle();
        CHECK(shell.guarded == 1);
        CHECK(opener->title().get() == (discard ? "pear" : "none"));
        CHECK((DocumentScreenHost::rootOf(*chooser) == nullptr) == discard);
    }
}

// Mutation: close in the task posted when onClose's list ended, without reading `pending` again (the screen is gone
// before the save its watch started has answered).
TEST_CASE("A close waits for a mutation that a watch starts from onClose's change", "[ui][host]") {
    Harness harness;
    Shell shell{harness, std::nullopt};
    auto const screen = std::move(*shell.mount("watchSaves", ParamMap{}));
    harness.settle();
    Outcome outcome;
    screen->requestClose(outcome.callback());
    harness.settle();
    REQUIRE(harness.dispatcher.calls.size() == 1);
    CHECK_FALSE(outcome.closed.has_value());
    CHECK(DocumentScreenHost::rootOf(*screen) != nullptr);
    harness.reply(0, "{}");
    CHECK(outcome.closed == std::optional<bool>{true});
}
