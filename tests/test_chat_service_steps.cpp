// SPDX-License-Identifier: Apache-2.0
//
// The chat service under random steps: turns started, stopped and read by two people on several connections, over a
// model, extra tools, a document source and a transcriber that answer when the test says, twice, or by throwing. A
// turn ends once and its last event says how; its events count up; and what the model is sent holds a result for each
// call.

// clang-format off
#include <morph/ui/value.hpp>
// clang-format on

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/testing/step_executor.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/chat/protocol.hpp>
#include <morph/ui/chat/service.hpp>
#include <morph/ui/service.hpp>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// NOLINTBEGIN(misc-use-internal-linkage): registered types must have external linkage.
namespace chat_steps_test {

struct Entry {
    std::int64_t id = 0;
    std::string text;
};
struct ReadEntries {};
struct AddEntry {
    std::string text;
};

struct EntriesModel {
    [[nodiscard]] std::vector<Entry> execute(ReadEntries const& /*action*/) const {
        return {Entry{.id = 1, .text = "h\xC3\xA9llo"}};
    }
    [[nodiscard]] Entry execute(AddEntry const& action) const { return Entry{.id = 2, .text = action.text}; }
};

}  // namespace chat_steps_test
// NOLINTEND(misc-use-internal-linkage)

using chat_steps_test::AddEntry;
using chat_steps_test::EntriesModel;
using chat_steps_test::ReadEntries;

BRIDGE_REGISTER_MODEL(EntriesModel, "ChatSteps_Entries")
BRIDGE_REGISTER_ACTION(EntriesModel, ReadEntries, "ChatSteps_Read")
BRIDGE_REGISTER_ACTION(EntriesModel, AddEntry, "ChatSteps_Add", ::morph::model::Loggable::No)
BRIDGE_REGISTER_RECORD(chat_steps_test::Entry, "ChatSteps_Entry")
BRIDGE_REGISTER_EFFECTS(AddEntry, morph::effects::changes<chat_steps_test::Entry>)

namespace {

using namespace std::chrono_literals;
namespace ui = morph::ui;
namespace chat = morph::ui::chat;
namespace wire = morph::wire;
using morph::backend::ConnectionId;

constexpr std::string_view kScreen = R"({
  "vocab": "ui/1", "id": "entries",
  "models": { "entries": { "type": "ChatSteps_Entries" } },
  "queries": { "read": { "model": "entries", "action": "ChatSteps_Read" } },
  "mutations": { "add": { "model": "entries", "action": "ChatSteps_Add" } },
  "view": { "kind": "text", "text": "Entries" } })";

// The token is the principal.
struct Authorizer final : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }
    [[nodiscard]] std::optional<std::string> authenticate(morph::session::Context const& ctx) const override {
        return ctx.token.empty() ? std::nullopt : std::optional{ctx.token};
    }
    [[nodiscard]] bool authorizeInstance(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                         std::string_view /*actionType*/, std::uint64_t /*modelId*/,
                                         std::string_view /*owner*/) const override {
        return true;
    }
};

// What the test answers later: the completions the service handed out.
struct Waiting {
    std::vector<chat::ProviderSink> models;
    std::vector<chat::TranscriberSink> transcriptions;
    std::vector<std::function<void(int)>> others;
};

struct Provider final : chat::IProvider {
    struct Call final : chat::IProviderCall {
        void cancel() override {}
    };

    Provider(std::weak_ptr<Waiting> into, std::shared_ptr<int> throws)
        : waiting{std::move(into)}, throwNext{std::move(throws)} {}

    [[nodiscard]] std::shared_ptr<chat::IProviderCall> stream(chat::Request request,
                                                              chat::ProviderSink sink) override {
        checkHistory(request.messages);
        if (std::exchange(*throwNext, 0) != 0) {
            throw std::runtime_error{"no route"};
        }
        if (auto const held = waiting.lock()) {
            held->models.push_back(std::move(sink));
        }
        return ++calls % 5 == 0 ? nullptr : std::make_shared<Call>();
    }

    // A provider refuses a history whose calls have no results, or that does not end with what the person said.
    static void checkHistory(std::vector<chat::Message> const& messages) {
        REQUIRE_FALSE(messages.empty());
        CHECK(messages.front().role == "user");
        CHECK(messages.front().results.empty());
        CHECK(messages.back().role == "user");
        for (std::size_t at = 0; at < messages.size(); ++at) {
            std::vector<chat::ToolCall> const& asked = messages.at(at).calls;
            if (asked.empty()) {
                continue;
            }
            REQUIRE(at + 1 < messages.size());
            std::vector<chat::ToolResult> const& results = messages.at(at + 1).results;
            CHECK(std::ranges::equal(asked, results, {}, &chat::ToolCall::id, &chat::ToolResult::callId));
        }
    }

    std::weak_ptr<Waiting> waiting;
    std::shared_ptr<int> throwNext;
    int calls = 0;
};

struct Transcriber final : chat::ITranscriber {
    struct Call final : chat::ITranscriberCall {
        void cancel() override {}
    };

    explicit Transcriber(std::weak_ptr<Waiting> into) : waiting{std::move(into)} {}

    [[nodiscard]] std::shared_ptr<chat::ITranscriberCall> transcribe(chat::TranscriptionInput input,
                                                                     chat::TranscriberSink sink) override {
        ++calls;
        if (calls % 7 == 0) {
            throw std::runtime_error{"no device"};
        }
        if (calls % 11 == 0) {
            throw 7;  // NOLINT(hicpp-exception-baseclass): a transcriber may throw anything
        }
        if (calls % 5 == 0) {
            sink.done(input.audio);
            return nullptr;
        }
        if (auto const held = waiting.lock()) {
            held->transcriptions.push_back(std::move(sink));
        }
        return calls % 3 == 0 ? nullptr : std::make_shared<Call>();
    }

    std::weak_ptr<Waiting> waiting;
    int calls = 0;
};

// Every event a connection was sent about its turns, by turn, and how often it heard that a dictation ended.
struct Events {
    std::map<std::uint64_t, std::vector<chat::TurnEvent>> turns;
    std::map<std::uint64_t, int> dictations;

    morph::backend::ConnectionWriter writer() {
        return {.write = [this](std::string const& frame) { heard(frame); }, .backlog = [] { return std::size_t{0}; }};
    }

    void heard(std::string const& frame) {
        wire::EventBody body;
        if (glz::read<glz::opts{.error_on_unknown_keys = false}>(body, wire::decode(frame).body) ||
            body.topic != chat::kChatTopic) {
            return;
        }
        if (auto const dictated = chat::readTranscriptionEvent(body.payload.str);
            dictated && dictated->kind == chat::kTranscriptionEventKind) {
            CHECK(++dictations[dictated->state.id] == 1);
            return;
        }
        auto const event = chat::readTurnEvent(body.payload.str);
        if (!event || event->turnId == 0) {
            return;
        }
        std::vector<chat::TurnEvent>& before = turns[event->turnId];
        if (!before.empty()) {
            CHECK(event->seq > before.back().seq);
            CHECK_FALSE(ends(before.back()));
        }
        before.push_back(*event);
    }

    static bool ends(chat::TurnEvent const& event) { return event.kind == "done" || event.kind == "error"; }
};

struct Asked {
    std::uint64_t id = 0;
    ConnectionId cid = 0;
    std::string owner;
    std::optional<chat::TurnState> ended;
};

class Steps {
public:
    explicit Steps(std::uint32_t seed) : _random{seed} {
        ui::author::CatalogFacts facts;
        facts.action<EntriesModel, ReadEntries>();
        facts.action<EntriesModel, AddEntry>();
        ui::UiRegistry registry{ui::ApplicationInfo{.id = "steps", .version = "1"}, facts.catalog()};
        ui::CatalogEntry entry;
        entry.id = "entries";
        REQUIRE(registry.addScreen(entry, std::string{kScreen}).has_value());
        auto built = registry.build();
        REQUIRE(built.has_value());
        chat::ChatOptions options;
        options.provider = std::make_shared<Provider>(_waiting, _throwNext);
        options.worker = &_worker;
        options.bundle = *built;
        options.systemPrompt = seed % 4 == 0 ? "" : "Help.";
        options.now = [clock = _clock] { return std::chrono::steady_clock::time_point{std::chrono::minutes{*clock}}; };
        options.limits.toolCallTimeout = 0ms;
        options.limits.maxTurnsPerConnection = 1 + (seed % 2);
        options.limits.maxToolCallsPerTurn = 5;
        options.limits.maxToolResultBytes = seed % 3 == 0 ? 10 : 1000;
        options.limits.maxMessagesPerConversation = seed % 5 == 0 ? 5 : 200;
        options.limits.maxDraftBytes = 400;
        options.limits.maxTextBytes = 10;
        if (seed % 3 != 0) {
            options.transcriber = std::make_shared<Transcriber>(_waiting);
        }
        if (seed % 4 != 1) {
            options.documentSource = [this](morph::session::Context const& /*session*/, std::string const& /*screen*/,
                                            auto const& done) { sourced(done); };
        }
        if (seed % 4 != 2) {
            options.draftCheck = [this](morph::session::Context const& /*session*/, std::string const& /*basedOn*/,
                                        std::string const& /*draft*/, auto const& done) {
                later([done](int how) {
                    done(how == 0 ? std::optional<std::string>{"not allowed"} : std::nullopt);
                    done(std::nullopt);
                });
            };
        }
        options.tools = tools();
        _service = std::make_shared<chat::ChatService>(std::move(options));
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<ui::UiService>(*built));
        config.services.push_back(_service);
        _server =
            std::make_shared<morph::backend::RemoteServer>(_pool, std::make_shared<Authorizer>(), std::move(config));
        for (int left = 0; left < 3; ++left) {
            open();
        }
    }

    void step() {
        switch (below(16)) {
            case 0:
            case 1:
                start();
                break;
            case 2:
            case 3:
            case 4:
            case 5:
                answerModel();
                break;
            case 6:
            case 7:
                answerOther();
                break;
            case 8:
                dictate();
                break;
            case 9:
                answerTranscription();
                break;
            case 10:
                stop();
                break;
            case 11:
                read();
                break;
            case 12:
                rarer();
                break;
            case 13:
                _worker.runOne();
                break;
            case 14:
                _pool.runOne();
                break;
            default:
                settle();
                break;
        }
    }

    // Everything that waits is answered: each turn has ended, in a state its last event names, for good.
    void finish() {
        for (int round = 0; round < 60; ++round) {
            settle();
            answerOther();
            answerTranscription();
            if (!_waiting->models.empty()) {
                chat::ProviderSink const sink = std::move(_waiting->models.front());
                _waiting->models.erase(_waiting->models.begin());
                sink.done(chat::Response{.text = "bye", .calls = {}, .opaque = {}});
            }
        }
        for (Asked& each : _turns) {
            check(each);
        }
        for (auto const& [id, events] : _events.turns) {
            CAPTURE(id);
            CHECK(std::ranges::count_if(events, Events::ends) <= 1);
        }
        for (auto const& [id, cid] : _dictations) {
            auto const reply =
                ask(chat::kTranscriptionKind, chat::writeMessage(chat::TranscriptionQuery{.id = id}), cid, "alice");
            auto const state = chat::readTranscriptionState(reply.body);
            REQUIRE(state.has_value());
            CHECK(state->status != chat::TranscriptionStatus::Running);
            CHECK(state->text.has_value() != state->error.has_value());
        }
        // What answers after the service is gone finds nothing to answer.
        start();
        settle();
        _server.reset();
        _service.reset();
        auto const left = std::exchange(*_waiting, Waiting{});
        for (auto const& answer : left.others) {
            answer(1);
        }
        for (auto const& sink : left.models) {
            sink.done(std::unexpected(std::string{"late"}));
        }
        settle();
    }

private:
    // Not a std distribution, whose numbers differ between standard libraries.
    std::size_t below(std::size_t end) { return _random() % end; }

    void later(std::function<void(int)> answer) { _waiting->others.push_back(std::move(answer)); }

    void settle() {
        for (int round = 0; round < 20 && _pool.runAll() + _worker.runAll() > 0; ++round) {
        }
    }

    void open() {
        ConnectionId const cid = _server->openConnection();
        _server->setConnectionWriter(cid, _events.writer());
        ask(ui::kHelloKind, R"({"vocabularies":["ui/1","expr/1"],"events":true})", cid, "alice");
        _connections.push_back(cid);
    }

    wire::Envelope ask(std::string_view kind, std::string body, ConnectionId cid, std::string const& token) {
        wire::Envelope env;
        env.kind = std::string{kind};
        env.body = std::move(body);
        return ask(std::move(env), cid, token);
    }

    wire::Envelope ask(wire::Envelope env, ConnectionId cid, std::string const& token) {
        env.callId = ++_calls;
        env.session.token = token;
        env.session.principal = token;
        std::optional<std::string> answer;
        _server->handle(wire::encode(env), [&answer](std::string const& text) { answer = text; }, cid);
        for (int left = 0; left < 100 && !answer; ++left) {
            _pool.runOne();
        }
        REQUIRE(answer.has_value());
        return wire::decode(*answer);
    }

    // The extra tools: one that is always offered and answers at once, one that answers later or throws, and one that
    // is offered only when it says so.
    std::vector<chat::ChatTool> tools() {
        std::vector<chat::ChatTool> out;
        out.push_back({.spec = {.name = "now", .description = "", .inputSchema = {}},
                       .offer = {},
                       .handler =
                           [](chat::ChatToolContext const& /*context*/, ui::Json const& /*arguments*/,
                              chat::ChatToolDone const& done) {
                               done({.text = "ok", .isError = false, .draft = std::nullopt, .stop = std::nullopt});
                               done({.text = "again", .isError = true, .draft = std::nullopt, .stop = "twice"});
                           },
                       .record = [](std::string const& arguments) -> std::string {
                           if (arguments.contains("secret")) {
                               throw std::runtime_error{"cannot be recorded"};
                           }
                           return arguments;
                       }});
        out.push_back({.spec = {.name = "late", .description = "", .inputSchema = {}},
                       .offer =
                           [](chat::ChatToolContext const& /*context*/, chat::ChatToolOfferDone const& done) {
                               done({.offered = true, .system = "Use late.", .carried = {}});
                           },
                       .handler = [this](chat::ChatToolContext const& context, ui::Json const& /*arguments*/,
                                         chat::ChatToolDone const& done) { ranLate(context.failedCalls, done); },
                       .record = {}});
        out.push_back({.spec = {.name = "maybe", .description = "", .inputSchema = {}},
                       .offer = [this](chat::ChatToolContext const& /*context*/,
                                       chat::ChatToolOfferDone const& done) { offered(done); },
                       .handler =
                           [](chat::ChatToolContext const& /*context*/, ui::Json const& /*arguments*/,
                              chat::ChatToolDone const& /*done*/) {
                               throw 3;  // NOLINT(hicpp-exception-baseclass): a handler may throw anything
                           },
                       .record = {}});
        return out;
    }

    void ranLate(std::size_t failedCalls, chat::ChatToolDone const& done) {
        if (below(8) == 0) {
            throw std::runtime_error{"broken"};
        }
        later([done, failedCalls](int how) {
            chat::ChatToolOutcome outcome{
                .text = "late", .isError = how == 0, .draft = std::nullopt, .stop = std::nullopt};
            if (how == 1) {
                outcome.draft = R"({"vocab":"ui/1"})";
            } else if (how == 2) {
                outcome.draft = std::string(500, 'x');
            } else if (how == 3 && failedCalls > 0) {
                outcome.stop = "enough";
            }
            done(outcome);
        });
    }

    void offered(chat::ChatToolOfferDone const& done) {
        switch (below(5)) {
            case 0:
                throw std::runtime_error{"broken"};
            case 1:
                throw 3;  // NOLINT(hicpp-exception-baseclass): an offer may throw anything
            case 2:
                later([done](int how) { done({.offered = how != 0, .system = {}, .carried = {}}); });
                break;
            default:
                done({.offered = true, .system = {}, .carried = {}});
                break;
        }
    }

    void sourced(std::function<void(std::expected<chat::ChatScreenSource, std::string>)> const& done) {
        later([done](int how) {
            if (how == 0) {
                done(std::unexpected(std::string{"no such screen"}));
            } else {
                done(chat::ChatScreenSource{.document = how == 1 ? "{" : std::string{kScreen}, .basedOn = "entries"});
            }
        });
    }

    void start() {
        chat::TurnRequest request;
        request.screenId = std::array{"entries", "entries", "elsewhere", "entries"}.at(below(4));
        request.title = below(2) == 0 ? "One" : "";
        request.identity = below(3) == 0 ? "1" : "";
        request.paramsJson = below(3) == 0 ? "{}" : "";
        request.text = std::array{"hi", "hi", "hi", "", "longer than ten"}.at(below(5));
        for (std::size_t left = below(3); left > 0; --left) {
            request.models.push_back({.path = "/models/entries",
                                      .alias = "entries",
                                      .modelType = below(6) == 0 ? "Nothing" : "ChatSteps_Entries",
                                      .instanceId = 1 + below(2),
                                      .primary = below(2) == 0 ? "1" : ""});
        }
        if (below(3) == 0) {
            request.draft = std::array{std::string{kScreen}, std::string{R"({"vocab":"ui/1"})"}, std::string{"[1]"},
                                       std::string{"{"}, std::string(500, 'x')}
                                .at(below(5));
        }
        if (below(6) == 0) {
            *_throwNext = 1;
        }
        std::string const owner = below(3) == 0 ? "bob" : "alice";
        ConnectionId const cid = below(12) == 0 ? 0 : _connections.at(below(_connections.size()));
        auto const reply = ask(chat::kTurnKind, chat::writeMessage(request), cid, owner);
        if (reply.kind != "ok") {
            CHECK_FALSE(reply.message.empty());
            return;
        }
        auto const accepted = chat::readTurnAccepted(reply.body);
        REQUIRE(accepted.has_value());
        _turns.push_back({.id = accepted->turnId, .cid = cid, .owner = owner, .ended = std::nullopt});
    }

    chat::Response response() {
        chat::Response out{.text = below(2) == 0 ? "said" : "", .calls = {}, .opaque = below(3) == 0 ? "o" : ""};
        for (std::size_t left = below(4); left > 0; --left) {
            out.calls.push_back(
                {.id = "call" + std::to_string(++_ids),
                 .name =
                     std::array{"now", "late", "maybe", "entries__ChatSteps_Read", "entries__ChatSteps_Add", "none"}
                         .at(below(6)),
                 .argumentsJson =
                     std::array{"", "{}", R"({"text":"new"})", "[1]", "{", R"({"secret":1})"}.at(below(6))});
        }
        return out;
    }

    void answerModel() {
        if (_waiting->models.empty()) {
            return;
        }
        std::size_t const at = below(_waiting->models.size());
        if (below(3) == 0) {
            _waiting->models.at(at).text(below(4) == 0 ? "" : "piece");
            return;
        }
        chat::ProviderSink const sink = std::move(_waiting->models.at(at));
        _waiting->models.erase(_waiting->models.begin() + static_cast<std::ptrdiff_t>(at));
        if (below(8) == 0) {
            sink.done(std::unexpected(std::string{"overloaded"}));
        } else {
            sink.done(response());
        }
        if (below(6) == 0) {
            sink.text("after the end");
        }
    }

    void answerOther() {
        if (_waiting->others.empty()) {
            return;
        }
        std::size_t const at = below(_waiting->others.size());
        auto const answer = std::move(_waiting->others.at(at));
        _waiting->others.erase(_waiting->others.begin() + static_cast<std::ptrdiff_t>(at));
        answer(static_cast<int>(below(5)));
    }

    void dictate() {
        chat::TranscribeRequest const request{
            .audio = std::array{"UklGRgABAgM=", "UklGRgABAgM=", "?", ""}.at(below(4)),
            .mediaType = below(6) == 0 ? "audio/mp3" : "audio/wav",
            .language = below(2) == 0 ? std::optional<std::string>{"en"} : std::nullopt};
        ConnectionId const cid = below(12) == 0 ? 0 : _connections.at(below(_connections.size()));
        auto const reply = ask(chat::kTranscribeKind, chat::writeMessage(request), cid, "alice");
        if (reply.kind == "ok") {
            auto const accepted = chat::readTranscribeAccepted(reply.body);
            REQUIRE(accepted.has_value());
            _dictations.emplace_back(accepted->id, cid);
        }
    }

    void answerTranscription() {
        if (_waiting->transcriptions.empty()) {
            return;
        }
        chat::TranscriberSink const sink = std::move(_waiting->transcriptions.back());
        _waiting->transcriptions.pop_back();
        if (below(3) == 0) {
            sink.done(std::unexpected(std::string{"silence"}));
        } else {
            sink.done("words");
        }
        sink.done("other words");
    }

    void stop() {
        std::string const owner = below(3) == 0 ? "bob" : "alice";
        ConnectionId const cid = _connections.at(below(_connections.size()));
        if (below(3) == 0) {
            CHECK(ask(chat::kEndKind, "", cid, owner).kind == "ok");
            // Ending a chat forgets the person's finished turns.
            std::erase_if(_turns, [&](Asked const& each) { return each.owner == owner; });
            return;
        }
        CHECK(ask(chat::kCancelKind, "", cid, owner).kind == "ok");
    }

    void read() {
        if (_turns.empty() || below(4) == 0) {
            ask(chat::kStateKind, below(3) == 0 ? "[" : "{}", _connections.front(), "alice");
            return;
        }
        check(_turns.at(below(_turns.size())));
    }

    // A turn read as ended reads the same from then on, until it is forgotten.
    void check(Asked& each) {
        CAPTURE(each.id);
        auto const reply =
            ask(chat::kStateKind, chat::writeMessage(chat::StateRequest{.turnId = each.id}), each.cid, each.owner);
        auto const state = chat::readTurnState(reply.body);
        REQUIRE(state.has_value());
        if (state->turnId == 0) {
            return;
        }
        if (each.ended) {
            CHECK(state->status == each.ended->status);
            CHECK(state->seq == each.ended->seq);
            CHECK(state->text == each.ended->text);
        }
        if (state->status != chat::TurnStatus::Running) {
            each.ended = *state;
        }
        CHECK((state->status == chat::TurnStatus::Failed) == !state->error.empty());
        auto const tools = static_cast<std::size_t>(
            std::ranges::count(state->parts, "tool", [](chat::TurnPart const& part) { return part.kind; }));
        CHECK(tools == state->steps.size());
    }

    void rarer() {
        switch (below(3)) {
            case 0:
                *_clock += 60 * static_cast<std::int64_t>(below(10));
                break;
            case 1: {
                std::size_t const at = below(_connections.size());
                _server->closeConnection(_connections.at(at));
                _connections.erase(_connections.begin() + static_cast<std::ptrdiff_t>(at));
                open();
                break;
            }
            default: {
                auto const reply = ask(wire::makeRegister("ChatSteps_Entries"), _connections.front(), "alice");
                CHECK(reply.kind == "ok");
                break;
            }
        }
    }

    std::mt19937 _random;
    Events _events;
    morph::testing::StepExecutor _pool;
    morph::testing::StepExecutor _worker;
    std::shared_ptr<Waiting> _waiting = std::make_shared<Waiting>();
    std::shared_ptr<int> _throwNext = std::make_shared<int>(0);
    std::shared_ptr<std::int64_t> _clock = std::make_shared<std::int64_t>(100'000);
    std::shared_ptr<chat::ChatService> _service;
    std::shared_ptr<morph::backend::RemoteServer> _server;
    std::vector<ConnectionId> _connections;
    std::vector<Asked> _turns;
    std::vector<std::pair<std::uint64_t, ConnectionId>> _dictations;
    std::uint64_t _calls = 0;
    std::uint64_t _ids = 0;
};

}  // namespace

// Mutations: in `keepStoppedRound`, add no result for the calls that did not answer (the next turn's history holds a
// call without one); in `onWorker`, let a completion answer again; in `endTranscription`, let a second answer count.
TEST_CASE("chat service: whatever answers in whatever order, a turn ends once and its history is whole",
          "[chat][service]") {
    std::uint32_t const seed = GENERATE(range(1U, 41U));
    CAPTURE(seed);
    Steps steps{seed};
    for (int step = 0; step < 400; ++step) {
        steps.step();
    }
    steps.finish();
}
