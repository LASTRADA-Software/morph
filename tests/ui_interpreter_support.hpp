// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/logger.hpp>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/testing/manual_scheduler.hpp>
#include <morph/testing/step_executor.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// @file
/// @brief The harness of the interpreter corpora: a scripted dispatcher whose replies a test sends in any order, a
///        host that records what it was asked, and a fixture that loads a document and mounts it on
///        `RecordingBackend`.

namespace morph::ui::testing {

/// @brief A failure with an error kind the harness's classifier reads back.
struct KindedError : std::runtime_error {
    /// @brief A failure.
    /// @param errorKind The error kind.
    /// @param text The text.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the only caller passes a kind and a text it names.
    KindedError(std::string errorKind, std::string const& text)
        : std::runtime_error{text}, kind{std::move(errorKind)} {}
    /// @brief The error kind.
    std::string kind;
};

/// @brief Every line `morph::log` writes while it lives, at every level.
struct LoggedLines {
    /// @brief The lines, oldest first.
    std::vector<std::string> lines;
    /// @brief The override that collects them.
    morph::log::ScopedLoggerOverride guard{
        [this](morph::log::LogLevel /*level*/, std::string_view line) { lines.emplace_back(line); },
        morph::log::LogLevel::debug};

    /// @brief Whether a line holds @p text.
    /// @param text The text.
    /// @return True when some line contains it.
    [[nodiscard]] bool hold(std::string_view text) const {
        return std::ranges::any_of(lines, [text](std::string const& line) { return line.contains(text); });
    }
};

/// @brief A dispatcher whose calls wait until the test answers them.
class ScriptedDispatcher final : public Dispatcher {
public:
    /// @brief One call.
    struct Call {
        std::string typeId;
        bridge::BindSharing sharing = bridge::BindSharing::Private;
        std::string instanceKey;
        std::size_t channel = 0;
        std::string action;
        std::string body;
        CallOptions options;
        async::Completion<std::string>::Promise promise;
        bool answered = false;
    };

    /// @brief A dispatcher whose replies are posted on @p owner.
    /// @param owner The runtime's owner.
    explicit ScriptedDispatcher(exec::IExecutor& owner) : _owner{&owner} {}

    [[nodiscard]] std::shared_ptr<ModelChannel> bind(std::string const& typeId, bridge::BindSharing sharing,
                                                     std::string const& instanceKey) override {
        binds.push_back(typeId + (sharing == bridge::BindSharing::Shared ? " shared " : " private ") + instanceKey);
        auto channel = std::make_shared<Channel>(*this, typeId, sharing, instanceKey, binds.size());
        _channels.push_back(channel);
        return channel;
    }

    /// @brief The channels bound and not given up yet.
    /// @return How many.
    [[nodiscard]] std::size_t liveChannels() const {
        return static_cast<std::size_t>(std::ranges::count_if(
            _channels, [](std::weak_ptr<ModelChannel> const& channel) { return !channel.expired(); }));
    }

    /// @brief Whether channels report an instance, or are still binding.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): a test double.
    bool factsBound = true;
    /// @brief Every call sent, oldest first.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): a test double.
    std::vector<Call> calls;
    /// @brief Every bind: `type shared|private key`.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): a test double.
    std::vector<std::string> binds;
    /// @brief Replies sent at once, by action.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): a test double.
    std::map<std::string, std::string, std::less<>> autoReply;
    /// @brief Whether `execute` throws in place of sending the call.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): a test double.
    bool executeThrows = false;

    /// @brief The calls of an action.
    /// @param action The action.
    /// @return How many were sent.
    [[nodiscard]] std::size_t count(std::string_view action) const {
        std::size_t total = 0;
        for (Call const& call : calls) {
            if (call.action == action) {
                ++total;
            }
        }
        return total;
    }

    /// @brief The index of the last call of an action.
    /// @param action The action.
    /// @return The index.
    [[nodiscard]] std::size_t last(std::string_view action) const {
        std::size_t index = calls.size();
        while (index > 0 && calls.at(index - 1).action != action) {
            --index;
        }
        if (index == 0) {
            FAIL("no call of " << action);
        }
        return index - 1;
    }

    /// @brief Answers a call.
    /// @param index The call.
    /// @param json  The reply.
    void reply(std::size_t index, std::string json) {
        Call& call = calls.at(index);
        REQUIRE_FALSE(call.answered);
        call.answered = true;
        call.promise.resolve(std::move(json));
    }

    /// @brief Fails a call.
    /// @param index The call.
    /// @param kind  The error kind.
    /// @param text  The text.
    void fail(std::size_t index, std::string kind = "error", std::string const& text = "it failed") {
        Call& call = calls.at(index);
        REQUIRE_FALSE(call.answered);
        call.answered = true;
        call.promise.reject(std::make_exception_ptr(KindedError{std::move(kind), text}));
    }

    /// @brief Answers a call as a transport does a server's `err`: a plain `std::runtime_error` carrying the text,
    ///        whose kind the session's own classifier decides.
    /// @param index The call.
    /// @param text  The `err` message.
    void failWithMessage(std::size_t index, std::string const& text) {
        Call& call = calls.at(index);
        REQUIRE_FALSE(call.answered);
        call.answered = true;
        call.promise.reject(std::make_exception_ptr(std::runtime_error{text}));
    }

    /// @brief Fails a call with @p error as it is.
    /// @param index The call.
    /// @param error The failure.
    void failWith(std::size_t index, std::exception_ptr error) {
        Call& call = calls.at(index);
        REQUIRE_FALSE(call.answered);
        call.answered = true;
        call.promise.reject(std::move(error));
    }

private:
    class Channel final : public ModelChannel {
    public:
        Channel(ScriptedDispatcher& owner, std::string typeId, bridge::BindSharing sharing, std::string key,
                std::size_t number)
            : _owner{&owner}, _typeId{std::move(typeId)}, _sharing{sharing}, _key{std::move(key)}, _number{number} {}

        [[nodiscard]] async::Completion<std::string> execute(std::string const& actionId, std::string const& bodyJson,
                                                             CallOptions options) override {
            if (_owner->executeThrows) {
                throw std::runtime_error{"the channel is broken"};
            }
            auto [completion, promise] = async::Completion<std::string>::makeSettleable(_owner->_owner);
            _owner->calls.push_back(Call{.typeId = _typeId,
                                         .sharing = _sharing,
                                         .instanceKey = _key,
                                         .channel = _number,
                                         .action = actionId,
                                         .body = bodyJson,
                                         .options = options,
                                         .promise = std::move(promise),
                                         .answered = false});
            if (auto const found = _owner->autoReply.find(actionId); found != _owner->autoReply.end()) {
                _owner->reply(_owner->calls.size() - 1, found->second);
            }
            return std::move(completion);
        }

        [[nodiscard]] ChannelFacts facts() const override {
            return _owner->factsBound ? ChannelFacts{.instanceId = 1000 + _number, .primary = _key} : ChannelFacts{};
        }

    private:
        ScriptedDispatcher* _owner;
        std::string _typeId;
        bridge::BindSharing _sharing;
        std::string _key;
        std::size_t _number;
    };

    exec::IExecutor* _owner;
    std::vector<std::weak_ptr<ModelChannel>> _channels;
};

/// @brief A host that records every request and answers as told.
class RecordingHost final : public InterpreterHost {
public:
    /// @brief What it was asked, one line each.
    std::vector<std::string> log;
    /// @brief The host commands it has.
    std::vector<std::string> commands;
    /// @brief What `hostCommand` throws once it has logged the command; nothing throws nothing.
    std::optional<std::string> commandThrows;
    /// @brief The backends it lists.
    std::vector<std::string> backends;
    /// @brief The last `navigate`'s result and cancel callbacks.
    std::function<void(Value)> onResult;
    /// @brief The last `navigate`'s cancel callback.
    std::function<void()> onCancel;
    /// @brief The last upload's callbacks.
    std::function<void(Value)> uploadProgress;
    /// @brief The last upload's completion.
    std::function<void(std::expected<Value, std::string>)> uploadDone;
    /// @brief The last download's completion.
    std::function<void(std::expected<Value, std::string>)> downloadDone;
    /// @brief The values `signIn` installed.
    std::vector<Value> signedIn;
    /// @brief How often permissions went stale.
    int stale = 0;
    /// @brief The last inline read's completion.
    std::function<void(std::expected<InlineFile, std::string>)> readDone;
    /// @brief The cap the last inline read was given.
    std::size_t readCap = 0;
    /// @brief The references `fetchFile` was asked for, with the completion that answers each, in order.
    std::vector<std::pair<std::string, std::function<void(std::expected<InlineFile, std::string>)>>> fetches;
    /// @brief The cap each `fetchFile` was given, in order.
    std::vector<std::size_t> fetchCaps;
    /// @brief Whether `fetchFile` answers at once and then returns false.
    bool answerThenRefuse = false;
    /// @brief The files `saveFile` was given, in order; each is answered `null` at once.
    std::vector<InlineFile> saved;
    /// @brief Whether `upload` and `download` answer "not supported".
    bool refuseTransfers = false;
    /// @brief Whether every other request answers "not supported".
    bool refuseAll = false;

    bool navigate(NavigateRequest const& request, std::function<void(Value)> result,
                  std::function<void()> cancel) override {
        log.push_back("navigate " + request.screen + " as " + request.as + " " +
                      glz::write_json(valueToJson(request.params)).value_or(""));
        onResult = std::move(result);
        onCancel = std::move(cancel);
        return !refuseAll;
    }
    bool closeSelf(std::string const& screen, std::optional<Value> result) override {
        log.push_back("close " + screen + (result ? " " + glz::write_json(valueToJson(*result)).value_or("") : ""));
        return !refuseAll;
    }
    bool hostCommand(std::string const& name, Value const& args) override {
        log.push_back("host " + name + " " + glz::write_json(valueToJson(args)).value_or(""));
        if (commandThrows) {
            throw std::runtime_error{*commandThrows};
        }
        return std::ranges::find(commands, name) != commands.end();
    }
    bool switchBackend(std::string const& name, std::function<void(std::expected<void, std::string>)> done) override {
        log.push_back("switchBackend " + name);
        if (std::ranges::find(backends, name) == backends.end()) {
            return false;
        }
        if (holdSwitches) {
            pendingSwitches.push_back(std::move(done));
        } else {
            done({});
        }
        return true;
    }
    /// @brief Keep each switch's `done` in `pendingSwitches` instead of committing it at once.
    bool holdSwitches = false;
    /// @brief The held switches' `done`, oldest first.
    std::vector<std::function<void(std::expected<void, std::string>)>> pendingSwitches;
    void resetPrefs(std::string const& screen, std::string const& point) override {
        log.push_back("resetPrefs " + screen + " " + point);
    }
    void setLocale(std::string const& locale) override { log.push_back("setLocale " + locale); }
    bool notify(std::string const& text, std::string const& role) override {
        log.push_back("notify " + role + " " + text);
        return !refuseAll;
    }
    bool signIn(Value const& reply) override {
        signedIn.push_back(reply);
        log.emplace_back("signIn");
        return !refuseAll;
    }
    void signOut() override { log.emplace_back("signOut"); }
    bool setAppValue(std::string const& name, Value const& value) override {
        log.push_back("app " + name + " " + glz::write_json(valueToJson(value)).value_or(""));
        return !refuseAll;
    }
    bool uploadFor(UploadRequest const& request, std::function<void(Value)> progress,
                   std::function<void(std::expected<Value, std::string>)> done) override {
        log.push_back("uploadFor " + request.modelType + " " + request.action);
        return InterpreterHost::uploadFor(request, std::move(progress), std::move(done));
    }
    bool upload(Value const& file, std::function<void(Value)> progress,
                std::function<void(std::expected<Value, std::string>)> done) override {
        log.push_back("upload " + glz::write_json(valueToJson(file)).value_or(""));
        uploadProgress = std::move(progress);
        uploadDone = std::move(done);
        return !refuseTransfers;
    }
    bool download(Value const& file, std::string const& option, Value const& name,
                  std::function<void(std::expected<Value, std::string>)> done) override {
        log.push_back("download " + glz::write_json(valueToJson(file)).value_or("") + " " + option + " " +
                      glz::write_json(valueToJson(name)).value_or(""));
        downloadDone = std::move(done);
        return !refuseTransfers;
    }
    bool readFile(Value const& file, std::size_t maxBytes,
                  std::function<void(std::expected<InlineFile, std::string>)> done) override {
        log.push_back("readFile " + glz::write_json(valueToJson(file)).value_or("") + " " + std::to_string(maxBytes));
        readCap = maxBytes;
        readDone = std::move(done);
        return !refuseTransfers;
    }
    bool fetchFile(Value const& file, std::size_t maxBytes,
                   std::function<void(std::expected<InlineFile, std::string>)> done) override {
        std::string const ref = file.asString() != nullptr ? *file.asString() : std::string{};
        log.push_back("fetchFile " + ref);
        fetchCaps.push_back(maxBytes);
        if (answerThenRefuse) {
            // A host that breaks the contract: it answers, then says it could not.
            done(InlineFile{.name = "p", .mediaType = "image/png", .bytes = "abc"});
            return false;
        }
        fetches.emplace_back(ref, std::move(done));
        return !refuseTransfers;
    }
    bool saveFile(InlineFile const& file, std::string const& option,
                  std::function<void(std::expected<Value, std::string>)> done) override {
        log.push_back("saveFile " + file.name + " " + option);
        if (refuseTransfers) {
            return false;
        }
        saved.push_back(file);
        done(Value{});
        return true;
    }
    void preferenceChanged(std::string const& screen, std::string const& point, Value const& value) override {
        log.push_back("pref " + screen + " " + point + " " + glz::write_json(valueToJson(value)).value_or(""));
    }
    void permissionsStale() override { ++stale; }
};

/// @brief Loads a document from JSON text, failing the test on a refusal.
/// @param text    The document.
/// @param catalog The catalog facts.
/// @return The document.
inline std::shared_ptr<Document const> loadOrFail(std::string_view text, Catalog catalog = {}) {
    auto loaded = loadDocumentText(text, LoadOptions{.catalog = std::move(catalog)});
    if (!loaded) {
        FAIL(loaded.error().message());
    }
    return std::make_shared<Document const>(std::move(*loaded));
}

/// @brief The catalog of the corpora: which models are keyed or stateless, and which fields are calculated or
///        secret.
/// @return The catalog.
inline Catalog corpusCatalog() {
    Catalog catalog;
    catalog.model = [](std::string_view type) -> std::optional<ModelInfo> {
        if (type == "Lims_SampleModel") {
            return ModelInfo{.stateless = false, .keyed = true};
        }
        if (type == "Lims_ClientModel") {
            return ModelInfo{.stateless = true, .keyed = false};
        }
        return ModelInfo{};
    };
    catalog.action = [](std::string_view action) -> std::optional<ActionInfo> {
        ActionInfo info;
        info.modelType = "Lims_SampleModel";
        if (action.starts_with("Lims_Client")) {
            info.modelType = "Lims_ClientModel";
        } else if (action.starts_with("Auth_")) {
            info.modelType = "Auth_SessionModel";
        } else if (action.starts_with("Lims_Cat")) {
            info.modelType = "Lims_CatalogModel";
        }
        if (action == "Auth_Token") {
            info.secretFields = {"token"};
        }
        if (action == "Auth_Login") {
            info.credential = true;
        }
        // A result row, keyed by `id`: the capture's reply updates it in every list holding it.
        ActionRecordInfo const resultsAtTop{.record = "Lims_Result", .keyField = "id", .paths = {""}};
        if (action == "Lims_ListResults") {
            info.calculatedFields = {"concentration"};
            info.records = {resultsAtTop};
        }
        // Server push (spec 8): `T_Row` is keyed by `code`, not `id`, so a patch must use the catalog's key field.
        ActionRecordInfo const rowsAtTop{.record = "T_Row", .keyField = "code", .paths = {""}};
        if (action == "Push_ListRows" || action == "Push_Rows") {
            info.records = {rowsAtTop};
        }
        if (action == "Push_Header") {
            info.records = {ActionRecordInfo{.record = "T_Row", .keyField = "code", .paths = {"header.rows"}}};
        }
        if (action == "Push_EditRow") {
            info.effects = std::vector<ActionEffect>{ActionEffect{.kind = "updates", .record = "T_Row"}};
            info.records = {rowsAtTop};
        }
        if (action == "Lims_CaptureConcentration") {
            info.effects = std::vector<ActionEffect>{ActionEffect{.kind = "updates", .record = "T_Row"},
                                                     ActionEffect{.kind = "updates", .record = "Lims_Result"}};
            info.records = {rowsAtTop, resultsAtTop};
        }
        if (action == "Push_RenameAll" || action == "Lims_DeleteSample") {
            info.effects = std::vector<ActionEffect>{ActionEffect{.kind = "changes", .record = "T_Row"}};
        }
        // The shell parts' probe: a stateless model whose count reads a keyed row, and an action that changes it.
        if (action == "Shell_Rows" || action == "Shell_Rename") {
            info.modelType = "Lims_ClientModel";
        }
        if (action == "Shell_Rows") {
            info.records = {rowsAtTop};
        }
        if (action == "Shell_Rename") {
            info.effects = std::vector<ActionEffect>{ActionEffect{.kind = "changes", .record = "T_Row"}};
        }
        if (action == "Push_Reset" || action == "Push_ResetForm") {
            info.effects = std::vector<ActionEffect>{ActionEffect{.kind = "changesInstance", .record = std::nullopt}};
        }
        return info;
    };
    // The actions a `form` node, a collection's editor and a wizard's steps build from.
    catalog.schema = [](std::string_view action) -> std::optional<std::string> {
        if (action == "Push_ResetForm") {
            return std::string{R"({"type":"object","title":"Reset","properties":{
              "note":{"type":"string","title":"Note","x-order":0}}})"};
        }
        if (action == "Lims_ConfirmSample") {
            return std::string{R"({"type":"object","title":"Confirm","properties":{
              "sampleId":{"type":"integer","title":"Sample","x-order":0}},"required":["sampleId"]})"};
        }
        if (action == "Lims_AttachSheet") {
            return std::string{R"({"type":"object","title":"Sheet","properties":{
              "sheet":{"type":"string","title":"Sheet","contentEncoding":"base64","x-order":0},
              "note":{"type":"string","title":"Note","x-order":1}}})"};
        }
        if (action == "Lims_RecordReadings") {
            return std::string{R"({"type":"object","title":"Readings","properties":{
              "sampleId":{"type":"integer","title":"Sample","x-order":0},
              "readings":{"type":"array","title":"Readings","x-order":1,"items":{"type":"object","properties":{
                "at":{"type":"string","title":"At","x-order":0},
                "value":{"type":"integer","title":"Value","x-order":1}},"required":["value"]}}},
              "required":["sampleId"]})"};
        }
        // Specimens entered in a grid: `grid_test_support.hpp`'s `kSpecimens`.
        if (action == "Lims_RecordSpecimens") {
            return std::string{R"({"type":"object","title":"Specimens","properties":{
  "sampleId":{"type":"integer","title":"Sample","x-order":0},
  "reviewer":{"type":["string","null"],"title":"Reviewer","x-order":1},
  "specimens":{"type":"array","title":"Specimens","x-order":2,"minItems":0,"maxItems":5,
    "items":{"type":"object","properties":{
      "label":{"type":["string","null"],"title":"Label","x-order":0},
      "mass":{"type":["object","null"],"title":"Mass","x-decimalPlaces":2,"x-order":1},
      "volume":{"type":["object","null"],"title":"Volume","x-decimalPlaces":1,"x-order":2},
      "density":{"type":["object","null"],"title":"Density","x-decimalPlaces":3,"x-readonly":true,
                 "x-computed":{"inputs":["mass","volume"]},"x-order":3},
      "limit":{"type":["object","null"],"title":"Limit","x-decimalPlaces":2,"x-readonly":true,"x-derived":true,
               "x-order":4},
      "note":{"type":["string","null"],"title":"Note","x-order":5}}}}},
  "required":["sampleId"],
  "x-rules":[{"kind":"readonlyWhen","fields":["specimens"],"when":{"kind":"engaged","fields":["reviewer"]}}]})"};
        }
        // A mass in kilograms (3 places) that is also entered in grams (1 place).
        if (action == "Lims_WeighSample") {
            return std::string{R"({"type":"object","title":"Weigh","properties":{
              "mass":{"type":["object","null"],"title":"Mass","x-decimalPlaces":3,
                "ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"},
                "x-unitAlternatives":[{"id":"g","display":"g","decimals":1,"num":1,"den":1000}],"x-order":0}},
              "required":["mass"]})"};
        }
        // A date and a date-time, entered in the session's date patterns.
        if (action == "Lims_ScheduleSample") {
            return std::string{R"({"type":"object","title":"Schedule","properties":{
              "day":{"type":["string","null"],"format":"date","title":"Day","x-order":0},
              "at":{"type":["string","null"],"format":"date-time","title":"At","x-order":1}}})"};
        }
        // A plain number shown and entered at 2 places.
        if (action == "Lims_MeasureTemperature") {
            return std::string{R"({"type":"object","title":"Measure","properties":{
              "reading":{"type":"number","title":"Reading","x-displayDecimals":2,"x-order":0}}})"};
        }
        // A typed list action a table pages: its query goes in the member marked `x-table`.
        if (action == "Lims_PageResults") {
            return std::string{R"({"type":"object","properties":{"query":{"type":"object","x-table":true}}})"};
        }
        if (action != "Lims_CaptureConcentration") {
            return std::nullopt;
        }
        return std::string{R"({"type":"object","title":"Capture","properties":{
          "sampleId":{"type":"integer","title":"Sample","x-order":0},
          "concentration":{"type":["object","null"],"title":"Concentration","x-decimalPlaces":2,
            "ExtUnits":{"unitAscii":"mg_per_L","unitUnicode":"mg/L"},"x-order":1},
          "rowIndex":{"type":["integer","null"],"x-order":2},
          "note":{"type":["string","null"],"title":"Note","x-order":3}},
          "required":["sampleId","concentration"]})"};
    };
    // The collection a `collection` node over the sample list builds from: its rows open the capture form.
    // `Lims_ListStale` answers the same document, which lists another action: a catalog out of step.
    catalog.view = [](std::string_view action) -> std::optional<std::string> {
        if (action != "Lims_ListSamples" && action != "Lims_ListStale") {
            return std::nullopt;
        }
        return std::string{R"({"v-kind":"collection","v-title":"Samples","v-query":"Lims_ListSamples",
          "v-rowKey":"id","v-columns":[{"field":"id","label":"ID","kind":"integer","v-hidden":true},
          {"field":"name","label":"Name"}],
          "v-rowAction":{"action":"Lims_CaptureConcentration","bind":{"sampleId":"id"}},
          "v-actions":[{"action":"Lims_DeleteSample","label":"Delete","bind":{"id":"id"},"confirm":true}]})"};
    };
    // The wizard a `wizard` node starting with the capture builds from: capture, then confirm the captured sample.
    catalog.wizard = [](std::string_view action) -> std::optional<std::string> {
        if (action != "Lims_CaptureConcentration") {
            return std::nullopt;
        }
        return std::string{R"({"w-title":"Capture flow","w-steps":[
          {"action":"Lims_CaptureConcentration","title":"Capture"},
          {"action":"Lims_ConfirmSample","title":"Confirm",
           "prefill":{"sampleId":"Lims_CaptureConcentration.sampleId"}}]})"};
    };
    return catalog;
}

/// @brief One client: an owner, a runtime, a clock, a session, a dispatcher, a host and a backend.
struct Harness {
    /// @brief A harness whose session has @p tools; development mode by default, so the inspector has a screen's
    ///        records to read.
    /// @param mode Whether the session's screens record what the inspector reads.
    explicit Harness(ui::DevelopmentTools mode = ui::DevelopmentTools::On) : tools{mode} {}

    /// @brief One watch request the session sent: its kind, its body, and how many calls the dispatcher had then.
    struct WatchSent {
        std::string kind;
        std::string body;
        std::size_t callsBefore = 0;
    };

    /// @brief A harness whose session sends its watch changes to `watches`, each answered at once.
    /// @param recordWatches Always true; selects this constructor.
    explicit Harness(bool recordWatches) : tools{ui::DevelopmentTools::On}, recording{recordWatches} {}

    /// @brief A harness whose session and documents read @p withCatalog.
    /// @param withCatalog   The catalog.
    /// @param recordWatches Whether the session's watch changes go to `watches`, each answered at once.
    explicit Harness(ui::Catalog withCatalog, bool recordWatches = false)
        : tools{ui::DevelopmentTools::On}, recording{recordWatches}, catalog{std::move(withCatalog)} {}

    ui::DevelopmentTools tools;
    bool recording = false;
    /// @brief What the session's options and `mount`'s load read.
    ui::Catalog catalog = corpusCatalog();
    /// @brief The watch requests sent, oldest first; only with `recordWatches`.
    std::vector<WatchSent> watches;
    /// @brief While set, each recorded watch request fails with this text instead of being answered.
    std::optional<std::string> watchFailure;
    morph::testing::StepExecutor owner;
    reactive::Runtime runtime{owner};
    reactive::testing::ManualScheduler scheduler;
    ui::Session session{runtime, SessionOptions{.scheduler = &scheduler,
                                                .clock = [this] { return scheduler.now(); },
                                                .keepUnused = std::chrono::minutes{5},
                                                .catalog = catalog,
                                                .classify = [](std::exception_ptr const& error) -> std::string {
                                                    try {
                                                        std::rethrow_exception(error);
                                                    } catch (KindedError const& kinded) {
                                                        return kinded.kind;
                                                    } catch (...) {
                                                        return ui::detail::defaultErrorKind(error);
                                                    }
                                                },
                                                .developmentTools = tools,
                                                .watcher = recordingWatcher()}};
    ScriptedDispatcher dispatcher{owner};
    RecordingHost host;
    ui::testing::RecordingBackend backend;
    std::vector<Refusal> diagnostics;
    Interpreter interpreter{session, dispatcher,
                            InterpreterOptions{.host = &host, .diagnostics = [this](Refusal const& refusal) {
                                                   diagnostics.push_back(refusal);
                                               }}};

    /// @brief Loads and mounts a document, then lets the owner run.
    /// @param text    The document.
    /// @param params  The params.
    /// @param options The mount options.
    /// @return The screen.
    std::unique_ptr<Screen> mount(std::string_view text, ValueRecord const& params = {},
                                  MountOptions const& options = {}) {
        auto screen = interpreter.mount(loadOrFail(text, catalog), params, backend, options);
        if (!screen) {
            FAIL(screen.error().message());
        }
        settle();
        return std::move(*screen);
    }

    /// @brief Runs everything posted to the owner.
    void settle() { owner.runAll(); }

    /// @brief The watcher of a recording harness; empty otherwise.
    /// @return It.
    ui::Watcher recordingWatcher() {
        if (!recording) {
            return {};
        }
        return [this](std::string const& kind, std::string const& body) {
            watches.push_back(WatchSent{.kind = kind, .body = body, .callsBefore = dispatcher.calls.size()});
            auto [completion, promise] = async::Completion<std::string>::makeSettleable(&owner);
            if (watchFailure) {
                promise.reject(std::make_exception_ptr(std::runtime_error{*watchFailure}));
            } else {
                promise.resolve(std::string{"{}"});
            }
            return std::move(completion);
        };
    }

    /// @brief Advances the clock, then settles.
    /// @param delta How far.
    void advance(std::chrono::milliseconds delta) {
        scheduler.advance(delta);
        settle();
    }

    /// @brief Answers a call, then settles.
    /// @param index The call.
    /// @param json  The reply.
    void reply(std::size_t index, std::string json) {
        dispatcher.reply(index, std::move(json));
        settle();
    }

    /// @brief Fails a call, then settles.
    /// @param index The call.
    /// @param kind  The error kind.
    void fail(std::size_t index, std::string kind = "error") {
        dispatcher.fail(index, std::move(kind));
        settle();
    }

    /// @brief Answers a call with a server's `err` message, as a transport raises it, and lets the owner run.
    /// @param index The call.
    /// @param text  The message.
    void failWithMessage(std::size_t index, std::string const& text) {
        dispatcher.failWithMessage(index, text);
        settle();
    }

    /// @brief Fails a call with @p error as it is, then settles.
    /// @param index The call.
    /// @param error The failure.
    void failWith(std::size_t index, std::exception_ptr error) {
        dispatcher.failWith(index, std::move(error));
        settle();
    }

    /// @brief The first widget of a kind whose property has a value.
    /// @param kind  The kind.
    /// @param name  The property.
    /// @param value The value.
    /// @return Its id.
    int find(std::string_view kind, std::string_view name, std::string_view value) const {
        auto const found = backend.find(kind, name, value);
        if (!found) {
            FAIL("no " << kind << " with " << name << "=" << value << " in\n" << backend.dump());
        }
        return *found;
    }

    /// @brief The widget whose test id is @p testId.
    /// @param kind   The kind.
    /// @param testId The test id.
    /// @return Its id.
    int byTestId(std::string_view kind, std::string_view testId) const { return find(kind, "testId", testId); }

    /// @brief A widget's text.
    /// @param testId The text widget's test id.
    /// @return Its text.
    std::string text(std::string_view testId) const {
        int const id = byTestId("Text", testId);
        std::string const plain = backend.prop(id, "text");
        // A text with runs is recorded as its runs; its text is their characters, joined.
        return plain.empty() ? detail::spansCharacters(backend.prop(id, "spans")) : plain;
    }
};

/// @brief Reads an expression in a screen.
/// @param screen The screen.
/// @param json   The expression's JSON.
/// @return The value's JSON text.
inline std::string readJson(Screen const& screen, std::string_view json) {
    auto parsed = parseJson(json);
    REQUIRE(parsed);
    return glz::write_json(valueToJson(screen.read(*parsed))).value_or("");
}

}  // namespace morph::ui::testing
