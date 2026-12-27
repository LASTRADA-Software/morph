// SPDX-License-Identifier: Apache-2.0

// The MCP adapter (spec 8 §11): an agent's tool calls run through the server on a connection of their own, with every
// check a GUI's calls get, and a GUI watching what they change is told.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/confirmation.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/records.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/agent.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/service.hpp>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// NOLINTBEGIN(misc-use-internal-linkage): registered types must have external linkage.
namespace agent_test {

struct Note {
    std::int64_t id = 0;
    std::string text;
};
struct ListNotes {};
struct AddNote {
    std::string text;
};
struct WipeNotes {};
/// Asks whether the notes before the last go too.
struct TrimNotes {};
struct Tally {
    std::string label;
};

struct Store {
    std::mutex mutex;
    std::vector<Note> notes;
};
inline Store& store() {
    static Store shared;
    return shared;
}

struct NotesModel {
    std::vector<Note> execute(ListNotes const& /*action*/) {
        std::scoped_lock const lock{store().mutex};
        return store().notes;
    }
    Note execute(AddNote const& action) {
        std::scoped_lock const lock{store().mutex};
        store().notes.push_back(Note{.id = static_cast<std::int64_t>(store().notes.size()) + 1, .text = action.text});
        return store().notes.back();
    }
    bool execute(WipeNotes const& /*action*/) {
        std::scoped_lock const lock{store().mutex};
        store().notes.clear();
        return true;
    }
    bool execute(TrimNotes const& /*action*/) {
        return morph::model::askUser({.id = "older",
                                      .code = "notes.trimOlder",
                                      .args = {{.name = "count", .value = "2"}},
                                      .answers = {"yes", "no"},
                                      .suggested = "no",
                                      .message = "delete 2 older notes?"}) == "yes";
    }
};

// Keyed: each key is an instance of its own, which counts the tallies made on it.
struct ShelfModel {
    using PrimaryKey = std::string;
    int count = 0;
    int execute(Tally const& /*action*/) { return ++count; }
};

}  // namespace agent_test
// NOLINTEND(misc-use-internal-linkage)

BRIDGE_REGISTER_MODEL(agent_test::NotesModel, "Ag_Notes")
BRIDGE_REGISTER_ACTION(agent_test::NotesModel, agent_test::ListNotes, "Ag_List")
BRIDGE_REGISTER_ACTION(agent_test::NotesModel, agent_test::AddNote, "Ag_Add")
BRIDGE_REGISTER_ACTION(agent_test::NotesModel, agent_test::WipeNotes, "Ag_Wipe")
BRIDGE_REGISTER_ACTION(agent_test::NotesModel, agent_test::TrimNotes, "Ag_Trim")
BRIDGE_REGISTER_MODEL(agent_test::ShelfModel, "Ag_Shelf")
BRIDGE_REGISTER_ACTION(agent_test::ShelfModel, agent_test::Tally, "Ag_Tally")
BRIDGE_REGISTER_RECORD(agent_test::Note, "Ag_Note")
BRIDGE_REGISTER_EFFECTS(agent_test::AddNote, morph::effects::changes<agent_test::Note>)
BRIDGE_REGISTER_EFFECTS(agent_test::WipeNotes, morph::effects::changes<agent_test::Note>)

namespace {

using namespace std::chrono_literals;
namespace ui = morph::ui;

// A screen naming every action, so the catalog lists each one the principal may run.
constexpr std::string_view kNotes = R"({
  "vocab": "ui/1", "id": "notes",
  "models": { "notes": { "type": "Ag_Notes" } },
  "queries": { "list": { "model": "notes", "action": "Ag_List" } },
  "mutations": { "add": { "model": "notes", "action": "Ag_Add" }, "wipe": { "model": "notes", "action": "Ag_Wipe" },
                 "trim": { "model": "notes", "action": "Ag_Trim" } },
  "view": { "kind": "text", "text": "Notes" } })";

// A screen over one shelf, a keyed instance.
constexpr std::string_view kShelf = R"({
  "vocab": "ui/1", "id": "shelf", "params": { "shelfKey": "string" },
  "models": { "shelf": { "type": "Ag_Shelf", "instance": { "ref": "shelfKey" } } },
  "mutations": { "tally": { "model": "shelf", "action": "Ag_Tally" } },
  "view": { "kind": "text", "text": "Shelf" } })";

// The token is the principal; `agent` may not wipe, and `nobody` may not run anything.
struct Authorizer final : morph::session::IAuthorizer {
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): IAuthorizer's signature.
    [[nodiscard]] bool authorize(morph::session::Context const& ctx, std::string_view /*modelType*/,
                                 std::string_view actionType) const override {
        return ctx.principal != "nobody" && !(ctx.principal == "agent" && actionType == "Ag_Wipe");
    }
    [[nodiscard]] std::optional<std::string> authenticate(morph::session::Context const& ctx) const override {
        return ctx.token.empty() ? std::nullopt : std::optional{ctx.token};
    }
};

// What the server wrote to a GUI connection: its events.
struct EventWire {
    std::mutex mutex;
    std::vector<std::string> sent;

    morph::backend::ConnectionWriter writer() {
        return {.write =
                    [this](std::string frame) {
                        std::scoped_lock const lock{mutex};
                        sent.push_back(std::move(frame));
                    },
                .backlog = [] { return std::size_t{0}; }};
    }

    std::size_t count() {
        std::scoped_lock const lock{mutex};
        return sent.size();
    }
};

struct Rig {
    Rig() {
        {
            std::scoped_lock const lock{agent_test::store().mutex};
            agent_test::store().notes.clear();
        }
        ui::author::CatalogFacts facts;
        facts.action<agent_test::NotesModel, agent_test::ListNotes>();
        facts.action<agent_test::NotesModel, agent_test::AddNote>();
        facts.action<agent_test::NotesModel, agent_test::WipeNotes>();
        facts.action<agent_test::NotesModel, agent_test::TrimNotes>();
        facts.action<agent_test::ShelfModel, agent_test::Tally>();
        ui::UiRegistry registry{ui::ApplicationInfo{.id = "notes", .version = "1"}, facts.catalog()};
        ui::CatalogEntry entry;
        entry.id = "notes";
        REQUIRE(registry.addScreen(entry, std::string{kNotes}).has_value());
        ui::CatalogEntry shelf;
        shelf.id = "shelf";
        REQUIRE(registry.addScreen(shelf, std::string{kShelf}).has_value());
        auto built = registry.build();
        REQUIRE(built.has_value());
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<ui::UiService>(*built));
        server =
            std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<Authorizer>(), std::move(config));
    }

    // A GUI connection that negotiated events and watches `Ag_Note`.
    morph::backend::ConnectionId gui() {
        auto const cid = server->openConnection();
        server->setConnectionWriter(cid, wire.writer());
        morph::wire::Envelope hello;
        hello.kind = std::string{ui::kHelloKind};
        hello.callId = 1;
        hello.session.token = "gui";
        hello.body = R"({"vocabularies":["ui/1","expr/1"],"events":true})";
        REQUIRE(morph::wire::decode(server->handleInline(morph::wire::encode(hello), cid)).kind == "ok");
        morph::wire::Envelope watch;
        watch.kind = std::string{morph::wire::kWatchKind};
        watch.callId = 2;
        watch.session.token = "gui";
        watch.body = R"({"records":["Ag_Note"],"instances":[]})";
        REQUIRE(morph::wire::decode(server->handleInline(morph::wire::encode(watch), cid)).kind == "ok");
        return cid;
    }

    std::unique_ptr<ui::McpAdapter> adapter(std::string token = "agent",
                                            std::function<bool(std::string_view)> toolFilter = {}) {
        // `authorize` reads the session as sent, so it carries the principal its token proves.
        morph::session::Context session;
        session.principal = token;
        session.token = std::move(token);
        return std::make_unique<ui::McpAdapter>(
            server, ui::McpOptions{.session = session, .callbacks = &callbacks, .toolFilter = std::move(toolFilter)});
    }

    morph::exec::ThreadPoolExecutor pool{2};
    // The adapter's owner, which this thread pumps: declared before the server, so it outlives every reply.
    morph::exec::MainThreadExecutor callbacks;
    std::shared_ptr<morph::backend::RemoteServer> server;
    EventWire wire;
};

// The adapter's reply to @p message, waited for on the adapter's owner.
std::optional<std::string> ask(Rig& rig, ui::McpAdapter& adapter, std::string const& message) {
    std::optional<std::optional<std::string>> replied;
    adapter.handle(message).then([&replied](std::optional<std::string> const& answer) { replied = answer; });
    auto const deadline = std::chrono::steady_clock::now() + 10s;
    while (!replied && std::chrono::steady_clock::now() < deadline) {
        rig.callbacks.runFor(10ms);
    }
    REQUIRE(replied.has_value());
    return *replied;
}

ui::Json json(std::optional<std::string> const& text) {
    REQUIRE(text.has_value());
    auto parsed = ui::parseJson(*text);
    REQUIRE(parsed.has_value());
    return *parsed;
}

std::string dump(ui::Json const& value) { return glz::write_json(value).value_or(std::string{}); }

std::vector<std::string> toolNames(ui::Json const& reply) {
    std::vector<std::string> names;
    for (auto const& tool : std::get<ui::Json::array_t>(reply["result"]["tools"].data)) {
        names.push_back(std::get<std::string>(tool["name"].data));
    }
    return names;
}

bool waitFor(auto done) {
    auto const deadline = std::chrono::steady_clock::now() + 5s;
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

constexpr std::string_view kAdd =
    R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"Ag_Add","arguments":{"text":"hello"}}})";

}  // namespace

TEST_CASE("initialize_answers_capabilities", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter,
                                R"({"jsonrpc":"2.0","id":1,"method":"initialize",)"
                                R"("params":{"protocolVersion":"2025-06-18","capabilities":{}}})"));
    CHECK(std::get<std::string>(reply["jsonrpc"].data) == "2.0");
    CHECK(dump(reply["id"]) == "1");
    CHECK(std::get<std::string>(reply["result"]["protocolVersion"].data) == "2025-06-18");
    CHECK(reply["result"]["capabilities"].contains("tools"));
    CHECK(std::get<std::string>(reply["result"]["serverInfo"]["name"].data) == "morph");
}

// Mutation: send the asked protocolVersion back whatever it is (an unsupported revision is claimed as supported).
TEST_CASE("initialize answers a protocol version it supports: the one asked when listed, else its newest",
          "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const answered = [&](std::string const& params) {
        auto const reply =
            json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":)" + params + "}"));
        return std::get<std::string>(reply["result"]["protocolVersion"].data);
    };
    CHECK(answered(R"({"protocolVersion":"2025-06-18","capabilities":{}})") == "2025-06-18");
    for (std::string const params : {R"({"protocolVersion":"1999-01-01"})", R"({"protocolVersion":"2099-12-31"})",
                                     R"({"protocolVersion":"not-a-version"})", R"({"protocolVersion":""})",
                                     R"({"protocolVersion":20250618})", R"({})"}) {
        CAPTURE(params);
        CHECK(answered(params) == "2025-06-18");
    }
}

// Mutation: list every action of the catalog, not only the permitted ones (Ag_Wipe appears).
TEST_CASE("tools_list_is_permitted_plus_evaluate", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})"));
    std::vector<std::string> names = toolNames(reply);
    std::ranges::sort(names);
    CHECK(names == std::vector<std::string>{"Ag_Add", "Ag_List", "Ag_Tally", "Ag_Trim", "evaluate"});
    for (auto const& tool : std::get<ui::Json::array_t>(reply["result"]["tools"].data)) {
        if (std::get<std::string>(tool["name"].data) == "Ag_Add") {
            CHECK(tool["inputSchema"]["properties"].contains("text"));
        }
    }
}

TEST_CASE("tools_call_runs_and_returns_result_text", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter, std::string{kAdd}));
    CHECK_FALSE(std::get<bool>(reply["result"]["isError"].data));
    auto const text = std::get<std::string>(reply["result"]["content"][0]["text"].data);
    CHECK(text == R"({"id":1,"text":"hello"})");
    auto const listed = json(ask(rig, *adapter,
                                 R"({"jsonrpc":"2.0","id":4,"method":"tools/call",)"
                                 R"("params":{"name":"Ag_List","arguments":{}}})"));
    CHECK(std::get<std::string>(listed["result"]["content"][0]["text"].data) == R"([{"id":1,"text":"hello"}])");
    // No `arguments` member is the same call with none.
    auto const bare =
        json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"Ag_List"}})"));
    REQUIRE(bare.contains("result"));
    CHECK(std::get<std::string>(bare["result"]["content"][0]["text"].data) == R"([{"id":1,"text":"hello"}])");
}

// Mutation: leave the answers out of the execute's session (the second call asks again).
TEST_CASE("a tool that asks answers with the question, and runs with the answer", "[push][agent][confirmation]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const call = [&](std::string const& arguments) {
        return json(ask(rig, *adapter,
                        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"Ag_Trim","arguments":)" +
                            arguments + "}}"));
    };
    auto const asked = call("{}");
    CHECK(std::get<bool>(asked["result"]["isError"].data));
    std::string const text = std::get<std::string>(asked["result"]["content"][0]["text"].data);
    CHECK(text.contains(R"("older")"));
    CHECK(text.contains("delete 2 older notes?"));
    CHECK(text.contains(R"(["yes","no"])"));

    auto const answered = call(R"({"confirmationAnswers":{"older":"yes"}})");
    CHECK_FALSE(std::get<bool>(answered["result"]["isError"].data));
    CHECK(std::get<std::string>(answered["result"]["content"][0]["text"].data) == "true");

    CHECK(call(R"({"confirmationAnswers":["yes"]})").contains("error"));
}

// Mutation: run the call without the session (the server refuses an unsigned execute) — or with it, through a path
// that skips `authorize` (the wipe runs and posts an event).
TEST_CASE("refused_call_is_error_and_posts_nothing", "[push][agent]") {
    Rig rig;
    auto const gui = rig.gui();
    static_cast<void>(gui);
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter,
                                R"({"jsonrpc":"2.0","id":5,"method":"tools/call",)"
                                R"("params":{"name":"Ag_Wipe","arguments":{}}})"));
    CHECK(std::get<bool>(reply["result"]["isError"].data));
    // A refused call changes nothing, so no event follows; give the coalescer its window to prove it.
    std::this_thread::sleep_for(200ms);
    CHECK(rig.wire.count() == 0);
}

// Mutation: open no connection of the adapter's own (call unscoped) — the GUI's watch still sees it, so instead drop
// the effects declaration of Ag_Add: no event reaches the GUI.
TEST_CASE("call_reaches_watching_gui_connection_as_event", "[push][agent]") {
    Rig rig;
    auto const gui = rig.gui();
    static_cast<void>(gui);
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter, std::string{kAdd}));
    REQUIRE_FALSE(std::get<bool>(reply["result"]["isError"].data));
    REQUIRE(waitFor([&] { return rig.wire.count() >= 1; }));
    std::scoped_lock const lock{rig.wire.mutex};
    auto const event = morph::wire::decode(rig.wire.sent.front());
    CHECK(event.kind == morph::wire::kEventKind);
    CHECK(event.body.contains("Ag_Note"));
}

TEST_CASE("unknown_method_is_32601", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":"x","method":"resources/list"})"));
    CHECK(dump(reply["id"]) == R"("x")");
    CHECK(dump(reply["error"]["code"]) == "-32601");
}

TEST_CASE("notification_gets_no_reply", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    CHECK_FALSE(ask(rig, *adapter, R"({"jsonrpc":"2.0","method":"notifications/initialized"})").has_value());
    CHECK_FALSE(ask(rig, *adapter, R"({"jsonrpc":"2.0","method":"tools/list"})").has_value());
}

TEST_CASE("evaluate_is_a_dry_run", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter,
                                R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"evaluate",)"
                                R"("arguments":{"action":"Ag_Add","body":{"text":"draft"}}}})"));
    CHECK_FALSE(std::get<bool>(reply["result"]["isError"].data));
    std::scoped_lock const lock{agent_test::store().mutex};
    CHECK(agent_test::store().notes.empty());
}

TEST_CASE("stdio_round_trip", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    std::istringstream in{R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})"
                          "\n\n"
                          R"({"jsonrpc":"2.0","method":"notifications/initialized"})"
                          "\n"
                          R"({"jsonrpc":"2.0","id":2,"method":"ping"})"
                          "\n"};
    std::ostringstream out;
    ui::serveStdio(*adapter, rig.callbacks, in, out);
    std::istringstream lines{out.str()};
    std::vector<std::string> replies;
    for (std::string line; std::getline(lines, line);) {
        replies.push_back(line);
    }
    REQUIRE(replies.size() == 2);
    CHECK(dump(json(replies.at(0))["id"]) == "1");
    CHECK(dump(json(replies.at(1))["id"]) == "2");
}

// Mutation: register a private instance for each key — another connection tallies a shelf of its own.
TEST_CASE("keyed_tool_runs_on_the_instance_it_names", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const listed = json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"));
    bool found = false;
    for (auto const& tool : std::get<ui::Json::array_t>(listed["result"]["tools"].data)) {
        if (std::get<std::string>(tool["name"].data) == "Ag_Tally") {
            found = true;
            CHECK(tool["inputSchema"]["properties"].contains("instance"));
            CHECK(dump(tool["inputSchema"]["required"]) == R"(["label","instance"])");
        }
    }
    REQUIRE(found);

    auto const tally = [&](std::string_view instance, ui::McpAdapter& through) {
        auto const reply = json(ask(rig, through,
                                    R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"Ag_Tally",)"
                                    R"("arguments":{"label":"x","instance":)" +
                                        std::string{instance} + "}}}"));
        REQUIRE_FALSE(std::get<bool>(reply["result"]["isError"].data));
        return std::get<std::string>(reply["result"]["content"][0]["text"].data);
    };
    CHECK(tally(R"("a")", *adapter) == "1");
    CHECK(tally(R"("a")", *adapter) == "2");
    CHECK(tally(R"("b")", *adapter) == "1");
    // The instance is the shared one under that key, so another connection's call reaches it too.
    auto other = rig.adapter();
    CHECK(tally(R"("a")", *other) == "3");

    auto const keyless = json(ask(rig, *adapter,
                                  R"({"jsonrpc":"2.0","id":3,"method":"tools/call",)"
                                  R"("params":{"name":"Ag_Tally","arguments":{"label":"x"}}})"));
    CHECK(dump(keyless["error"]["code"]) == "-32602");
}

TEST_CASE("faults_answer_as_json_rpc_errors", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const unparsed = json(ask(rig, *adapter, "{not json"));
    CHECK(dump(unparsed["id"]) == "null");
    CHECK(dump(unparsed["error"]["code"]) == "-32700");
    auto const noMethod = json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":7})"));
    CHECK(dump(noMethod["id"]) == "7");
    CHECK(dump(noMethod["error"]["code"]) == "-32600");
    auto const noTool = json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{}})"));
    CHECK(dump(noTool["error"]["code"]) == "-32602");
    auto const unknownTool = json(ask(rig, *adapter,
                                      R"({"jsonrpc":"2.0","id":9,"method":"tools/call",)"
                                      R"("params":{"name":"Ag_Missing","arguments":{}}})"));
    CHECK(dump(unknownTool["error"]["code"]) == "-32602");
    auto const badArguments = json(ask(rig, *adapter,
                                       R"({"jsonrpc":"2.0","id":10,"method":"tools/call",)"
                                       R"("params":{"name":"Ag_Add","arguments":[1]}})"));
    CHECK(dump(badArguments["error"]["code"]) == "-32602");
}

TEST_CASE("evaluate_tool_requires_action_and_body", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})"));
    for (auto const& tool : std::get<ui::Json::array_t>(reply["result"]["tools"].data)) {
        if (std::get<std::string>(tool["name"].data) == "evaluate") {
            CHECK(dump(tool["inputSchema"]["required"]) == R"(["action","body"])");
        }
    }
    auto const unknown = json(ask(rig, *adapter,
                                  R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"evaluate",)"
                                  R"("arguments":{"action":"Ag_Missing","body":{}}}})"));
    CHECK(dump(unknown["error"]["code"]) == "-32602");
}

// Mutation: build the adapter anyway (no throw), for either missing part.
TEST_CASE("an adapter needs a server and a callbacks executor", "[push][agent]") {
    Rig rig;
    CHECK_THROWS_AS(ui::McpAdapter(nullptr, ui::McpOptions{.callbacks = &rig.callbacks}), std::invalid_argument);
    CHECK_THROWS_AS(ui::McpAdapter(rig.server, ui::McpOptions{}), std::invalid_argument);
}

// Mutation: answer a notification that names no method with an error, or a non-object with nothing.
TEST_CASE("a message without a method is answered only when it could be a request", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    CHECK_FALSE(ask(rig, *adapter, R"({"jsonrpc":"2.0"})").has_value());
    auto const array = json(ask(rig, *adapter, "[1]"));
    CHECK(dump(array["error"]["code"]) == "-32600");
    CHECK(dump(array["id"]) == "null");
}

// Mutation: key an instance given as a number by something other than its text.
TEST_CASE("a keyed tool's instance given as a number is the shared instance of its text", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const tally = [&](std::string_view instance) {
        auto const reply = json(ask(rig, *adapter,
                                    R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"Ag_Tally",)"
                                    R"("arguments":{"label":"x","instance":)" +
                                        std::string{instance} + "}}}"));
        REQUIRE_FALSE(std::get<bool>(reply["result"]["isError"].data));
        return std::get<std::string>(reply["result"]["content"][0]["text"].data);
    };
    CHECK(tally("7") == "1");
    CHECK(tally(R"("7")") == "2");
    auto const withNull = json(ask(rig, *adapter,
                                   R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"Ag_Tally",)"
                                   R"("arguments":{"label":"x","instance":null}}})"));
    CHECK(dump(withNull["error"]["code"]) == "-32602");
}

// Mutation: list a tool for an action the principal may not run.
TEST_CASE("a principal who may run nothing lists only evaluate", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter("nobody");
    auto const reply = json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})"));
    CHECK(toolNames(reply) == std::vector<std::string>{"evaluate"});
}

// Mutation: send the body as `null` when the call gives none.
TEST_CASE("evaluate without a body evaluates the empty one", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter();
    auto const reply = json(ask(rig, *adapter,
                                R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"evaluate",)"
                                R"("arguments":{"action":"Ag_Add"}}})"));
    REQUIRE(reply.contains("result"));
    CHECK_FALSE(std::get<bool>(reply["result"]["isError"].data));
    CHECK(std::get<std::string>(reply["result"]["content"][0]["text"].data).contains("text"));
}

namespace {

// What the adapter answers on each of the three paths that resolve a tool, all naming @p action.
struct ThreePaths {
    std::vector<std::string> listed;
    ui::Json called;
    ui::Json evaluated;
};

ThreePaths throughEveryPath(Rig& rig, ui::McpAdapter& adapter, std::string const& action) {
    ThreePaths seen;
    seen.listed = toolNames(json(ask(rig, adapter, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")));
    std::ranges::sort(seen.listed);
    seen.called = json(ask(rig, adapter,
                           R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":")" + action +
                               R"(","arguments":{"text":"x"}}})"));
    seen.evaluated = json(ask(rig, adapter,
                              R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"evaluate",)"
                              R"("arguments":{"action":")" +
                                  action + R"(","body":{"text":"x"}}}})"));
    return seen;
}

std::string errorMessage(ui::Json const& reply) {
    REQUIRE(reply.contains("error"));
    return std::get<std::string>(reply["error"]["message"].data);
}

std::size_t noteCount() {
    std::scoped_lock const lock{agent_test::store().mutex};
    return agent_test::store().notes.size();
}

}  // namespace

// Spec rule: a hidden action is absent from `tools/list` and refused by `tools/call` and `evaluate` exactly as an
// unknown one. Mutation: apply the filter to `tools/list` only (the call still runs and adds a note, and `evaluate`
// still answers a result).
TEST_CASE("a tool filter hides an action from tools/list, tools/call and evaluate like an unknown one",
          "[push][agent]") {
    Rig rig;
    std::vector<std::string> asked;
    auto adapter = rig.adapter("agent", [&asked](std::string_view action) {
        asked.emplace_back(action);
        return action != "Ag_Add";
    });
    auto const hidden = throughEveryPath(rig, *adapter, "Ag_Add");
    CHECK(hidden.listed == std::vector<std::string>{"Ag_List", "Ag_Tally", "Ag_Trim", "evaluate"});
    CHECK(dump(hidden.called["error"]["code"]) == "-32602");
    CHECK(dump(hidden.evaluated["error"]["code"]) == "-32602");
    CHECK(noteCount() == 0);

    // The same refusals, word for word, as for an id the catalog does not list.
    auto const unknown = throughEveryPath(rig, *adapter, "Ag_Missing");
    CHECK(errorMessage(hidden.called) == "no tool named Ag_Add");
    CHECK(errorMessage(unknown.called) == "no tool named Ag_Missing");
    CHECK(errorMessage(hidden.evaluated) == errorMessage(unknown.evaluated));

    // The filter is asked about action ids only, never about `evaluate`, the adapter's own tool.
    CHECK_FALSE(std::ranges::contains(asked, std::string{"evaluate"}));

    // A tool the filter keeps still runs.
    auto const listed = json(ask(rig, *adapter,
                                 R"({"jsonrpc":"2.0","id":4,"method":"tools/call",)"
                                 R"("params":{"name":"Ag_List","arguments":{}}})"));
    CHECK_FALSE(std::get<bool>(listed["result"]["isError"].data));
}

// Spec rule: the filter only narrows what the catalog permits; it never widens it. Mutation: list every action the
// catalog knows that the filter accepts (Ag_Wipe, which `agent` may not run, appears).
TEST_CASE("a tool filter that accepts everything offers no action the catalog does not permit", "[push][agent]") {
    Rig rig;
    auto const gui = rig.gui();
    static_cast<void>(gui);
    auto adapter = rig.adapter("agent", [](std::string_view /*action*/) { return true; });
    auto names = toolNames(json(ask(rig, *adapter, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")));
    std::ranges::sort(names);
    CHECK(names == std::vector<std::string>{"Ag_Add", "Ag_List", "Ag_Tally", "Ag_Trim", "evaluate"});
    // A call to the unpermitted action still reaches the server, which refuses it: the authorizer stays the boundary.
    auto const wipe = json(ask(rig, *adapter,
                               R"({"jsonrpc":"2.0","id":2,"method":"tools/call",)"
                               R"("params":{"name":"Ag_Wipe","arguments":{}}})"));
    CHECK(std::get<bool>(wipe["result"]["isError"].data));
    std::this_thread::sleep_for(200ms);
    CHECK(rig.wire.count() == 0);
}

// Spec rule: a filter that throws hides the action it was asked about, and the request is answered as for an unknown
// one. Mutation: let the throw escape the resolver (the reply never comes, or the call runs).
TEST_CASE("a tool filter that throws hides the action it was asked about", "[push][agent]") {
    Rig rig;
    auto adapter = rig.adapter("agent", [](std::string_view action) -> bool {
        if (action == "Ag_Add") {
            throw std::runtime_error{"the host's filter failed"};
        }
        return true;
    });
    auto const seen = throughEveryPath(rig, *adapter, "Ag_Add");
    CHECK(seen.listed == std::vector<std::string>{"Ag_List", "Ag_Tally", "Ag_Trim", "evaluate"});
    CHECK(errorMessage(seen.called) == "no tool named Ag_Add");
    CHECK(dump(seen.evaluated["error"]["code"]) == "-32602");
    CHECK(noteCount() == 0);
}
