// SPDX-License-Identifier: Apache-2.0
//
// The whole chain, through the real shell: what a person types in the chat panel runs on the server, reaches the
// journal with a mark, and appears on the open screen by push.

#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/core/backend.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/chat/protocol.hpp>
#include <morph/ui/chat/service.hpp>
#include <morph/ui/service.hpp>
#include <morph/ui/testing/fake_chat_provider.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <testkit/db_fixture.hpp>
#include <testkit/fake_app_context.hpp>
#include <testkit/release_server.hpp>
#include <testkit/wait.hpp>
#include <utility>
#include <vector>

#include "lims/lab/models/ignition_model.hpp"
#include "lims_screens.hpp"

namespace {

namespace chat = morph::ui::chat;
namespace ui = morph::ui;
using morph::ladder::testkit::DbFixture;

// Everyone is the one technician the session says, and every action is allowed: this is about the chain and not its
// checks, which the chat service's own tests cover.
struct Authorizer final : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }
    [[nodiscard]] std::optional<std::string> authenticate(morph::session::Context const& /*ctx*/) const override {
        return std::string{"tech"};
    }
};

// LIMS behind a server on one connection, as a client over a socket would have it, with a chat on a scripted provider.
class ChatSource final : public morph::client::Source {
public:
    explicit ChatSource(std::shared_ptr<chat::IProvider> provider) : _provider{std::move(provider)} {}
    ~ChatSource() override { close(); }
    ChatSource(ChatSource const&) = delete;
    ChatSource& operator=(ChatSource const&) = delete;
    ChatSource(ChatSource&&) = delete;
    ChatSource& operator=(ChatSource&&) = delete;

    // The last chat turn the client sent, as it left the client.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): the test reads it.
    std::optional<chat::TurnRequest> lastTurn;

protected:
    [[nodiscard]] std::expected<Transport, ui::ConnectError> connect(ui::AppContext& /*context*/) override {
        auto bundle = lims::screens::bundle();
        REQUIRE(bundle.has_value());
        _workers = std::make_unique<morph::exec::ThreadPoolExecutor>(2);
        _chatWorker = std::make_unique<morph::exec::ThreadPoolExecutor>(2);
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<ui::UiService>(*bundle));
        chat::ChatOptions options;
        options.provider = _provider;
        options.worker = _chatWorker.get();
        options.bundle = *bundle;
        config.services.push_back(std::make_shared<chat::ChatService>(std::move(options)));
        _server = std::make_shared<morph::backend::RemoteServer>(*_workers, std::make_shared<Authorizer>(),
                                                                 std::move(config));
        auto const cid = _server->openConnection();
        // Weak: the source keeps its exchange after `disconnect()`, which ends the server's pool.
        ui::Exchange exchange = [this, weak = std::weak_ptr{_server}, cid](
                                    morph::wire::Envelope const& request,
                                    std::function<void(ui::ExchangeReply)> const& done) {
            auto const server = weak.lock();
            if (!server) {
                done(std::unexpected(std::string{"the source is closed"}));
                return;
            }
            if (request.kind == chat::kTurnKind) {
                if (auto turn = chat::readTurnRequest(request.body)) {
                    lastTurn = std::move(*turn);
                }
            }
            done(morph::wire::decode(server->handleInline(morph::wire::encode(request), cid)));
        };
        return Transport{.backend = std::make_unique<morph::backend::SimulatedRemoteBackend>(*_server, cid),
                         .exchange = std::move(exchange),
                         .serverEvents = true};
    }

    void disconnect() override {
        morph::ladder::testkit::releaseServer(_server);
        _chatWorker.reset();
        _workers.reset();
    }

private:
    std::shared_ptr<chat::IProvider> _provider;
    std::unique_ptr<morph::exec::ThreadPoolExecutor> _workers;
    std::unique_ptr<morph::exec::ThreadPoolExecutor> _chatWorker;
    std::shared_ptr<morph::backend::RemoteServer> _server;
};

// The log every ignition instance in this binary writes to. It belongs to whichever rig is pumping.
struct SharedLog {
    morph::exec::MainThreadExecutor owner;
    std::shared_ptr<morph::journal::InMemoryActionLog> log =
        std::make_shared<morph::journal::InMemoryActionLog>(owner);
    SharedLog() { lims::attachIgnitionLog(log); }
};

SharedLog& sharedLog() {
    static SharedLog shared;
    return shared;
}

struct Rig {
    DbFixture db;
    SharedLog& shared = sharedLog();
    std::size_t logBefore = shared.log->entries().size();
    std::shared_ptr<chat::testing::FakeChatProvider> fake = std::make_shared<chat::testing::FakeChatProvider>();
    morph::examples::testing::FakeAppContext context;
    ui::testing::RecordingBackend backend;
    ChatSource source{fake};
    std::unique_ptr<ui::MountedShell> shell;
    std::vector<std::string> problems;

    Rig() {
        backend.setWidthClass("expanded");
        std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
        source.open(context,
                    [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
        REQUIRE(pump([&opened] { return opened.has_value(); }));
        REQUIRE(opened->has_value());
        shell = morph::client::mountShell(
            context, backend, std::move(*opened), source,
            morph::client::ShellOptions{.startScreen = std::string{lims::screens::kIgnition},
                                        .onProblem = [this](std::string const& text) { problems.push_back(text); }});
        REQUIRE(pump([this] { return backend.find("Button", "testId", "ignition_add").has_value(); }));
        // Enabled, not only present: the input opens once the screen behind it is the active one.
        REQUIRE(pump([this] {
            auto const input = backend.find("TextInput", "testId", "chat_input");
            return input.has_value() && backend.prop(*input, "enabled") != "false";
        }));
    }

    ~Rig() {
        shell.reset();
        source.close();
    }
    Rig(Rig const&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig&&) = delete;

    template <typename Pred>
    [[nodiscard]] bool pump(Pred done, std::chrono::milliseconds budget = std::chrono::seconds{10}) {
        return morph::examples::testing::pumpUntil(
            context.owner(),
            [&] {
                shared.owner.runFor(std::chrono::milliseconds{1});
                return done();
            },
            budget);
    }

    // Waits for the input to take text first: it is disabled while the previous turn runs, which can last a round
    // trip after that turn's reply is shown, and a message submitted then would be dropped.
    void say(std::string text) {
        auto const input = backend.find("TextInput", "testId", "chat_input");
        REQUIRE(input.has_value());
        REQUIRE(pump([&] { return backend.prop(*input, "enabled") != "false"; }));
        backend.submit(*input, std::move(text));
    }

    [[nodiscard]] bool showsText(std::string_view text) const { return backend.dump().contains(text); }

    // What a mass's field shows, in the first test on the screen.
    [[nodiscard]] std::string field(std::string const& name) const {
        auto const input = backend.find("TextInput", "testId", "field_" + name);
        return input ? backend.prop(*input, "text") : std::string{};
    }

    void add() { backend.click(*backend.find("Button", "testId", "ignition_add")); }

    [[nodiscard]] bool hasTest() {
        return pump([&] { return backend.find("Column", "testId", "ignition_test_row").has_value(); });
    }

    [[nodiscard]] bool saveForm() {
        auto const button = backend.find("Button", "testId", "form_submit");
        if (!button || !pump([&] { return backend.prop(*button, "enabled") != "false"; })) {
            return false;
        }
        backend.click(*button);
        return true;
    }

    [[nodiscard]] std::vector<morph::journal::LogEntry> journal(std::size_t expected) {
        static_cast<void>(pump([&] { return shared.log->entries().size() >= logBefore + expected; }));
        auto const all = shared.log->entries();
        return {all.begin() + static_cast<std::ptrdiff_t>(logBefore), all.end()};
    }

    void scriptCall(std::string name, std::string arguments, std::string reply) const {
        fake->script(chat::Response{
            .text = "",
            .calls = {chat::ToolCall{.id = "1", .name = std::move(name), .argumentsJson = std::move(arguments)}},
            .opaque = {}});
        fake->script(chat::Response{.text = std::move(reply), .calls = {}, .opaque = {}});
    }
};

}  // namespace

// Checked by mutation: with RecordIgnitionValues declaring no effect, the screen keeps showing no values and this
// fails.
TEST_CASE("the_chat_utterances_appear_on_the_mounted_screen", "[lims][ignition][chat]") {
    Rig rig;
    CHECK_FALSE(rig.showsText("ignition_test_row"));

    rig.scriptCall("ignition__AddIgnitionTest", "{}", "Added.");
    rig.say("add ignition test");
    REQUIRE(rig.pump([&] { return rig.backend.find("Column", "testId", "ignition_test_row").has_value(); }));

    rig.scriptCall(
        "ignition__RecordIgnitionValues",
        R"({"id":1,"container":{"num":100,"den":1,"dp":3},"before":{"num":299,"den":1,"dp":3},"after":{"num":223,"den":1,"dp":3}})",
        "Recorded.");
    REQUIRE(rig.pump([&] { return rig.showsText("Added."); }));
    rig.say("container 100, before 299, after 223");
    // The form's own fields: the numbers alone would also match what was typed in the chat.
    REQUIRE(rig.pump([&] {
        return rig.field("container").starts_with("100") && rig.field("before").starts_with("299") &&
               rig.field("after").starts_with("223");
    }));
    CHECK(rig.pump([&] { return rig.showsText("Result: -0.1206"); }));
    CHECK(rig.pump([&] { return rig.showsText("Recorded."); }));
    CHECK(rig.problems.empty());

    auto const entries = rig.journal(2);
    REQUIRE(entries.size() == 2);
    CHECK(entries.at(0).actionType == "AddIgnitionTest");
    CHECK(entries.at(0).principal == "tech");
    CHECK(entries.at(0).originKind == "assistant");
    CHECK(entries.at(1).actionType == "RecordIgnitionValues");
    CHECK(entries.at(1).originText == "container 100, before 299, after 223");

    // The second turn saw the first: the same conversation, so "this test" has something to refer to.
    auto const asked = rig.fake->requests();
    REQUIRE(asked.size() == 4);
    CHECK(asked.at(2).messages.front().text == "add ignition test");
    CHECK(asked.at(0).system.contains("lims.ignition"));
}

// Mutation: mark every entry as the assistant's.
TEST_CASE("the_same_action_from_the_button_is_journaled_once_with_no_mark", "[lims][ignition][chat]") {
    Rig rig;
    rig.backend.click(*rig.backend.find("Button", "testId", "ignition_add"));
    REQUIRE(rig.pump([&] { return rig.backend.find("Column", "testId", "ignition_test_row").has_value(); }));
    auto const entries = rig.journal(1);
    REQUIRE(entries.size() == 1);
    CHECK(entries.front().actionType == "AddIgnitionTest");
    CHECK(entries.front().originKind.empty());
}

// Mutation: leave the screen's instances out of the turn (the assistant's calls have nothing to run on).
TEST_CASE("a_turn_names_the_screens_own_instance", "[lims][ignition][chat]") {
    Rig rig;
    rig.scriptCall("ignition__AddIgnitionTest", "{}", "Added.");
    rig.say("add ignition test");
    REQUIRE(rig.pump([&] { return rig.showsText("Added."); }));
    REQUIRE(rig.source.lastTurn.has_value());
    REQUIRE(rig.source.lastTurn->models.size() == 1);
    CHECK(rig.source.lastTurn->models.front().alias == "ignition");
    CHECK(rig.source.lastTurn->models.front().instanceId != 0);
    CHECK(rig.source.lastTurn->screenId == lims::screens::kIgnition);
    bool offered = false;
    auto const asked = rig.fake->requests();
    for (chat::ToolSpec const& tool : asked.at(0).tools) {
        offered = offered || tool.name == "ignition__RecordIgnitionValues";
    }
    CHECK(offered);
}

// Mutation: leave the form off the screen, or its action off the model.
TEST_CASE("a_person_can_add_a_test_and_type_its_values_with_no_chat", "[lims][ignition]") {
    Rig rig;
    rig.add();
    REQUIRE(rig.hasTest());
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_container"), "100");
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_before"), "299");
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_after"), "223");
    REQUIRE(rig.saveForm());
    CHECK(rig.pump([&] { return rig.showsText("Result: -0.1206"); }));
    CHECK(rig.fake->calls() == 0);
    // Added and saved by hand: journaled, and with no mark.
    auto const entries = rig.journal(2);
    REQUIRE(entries.size() == 2);
    CHECK(entries.at(1).actionType == "RecordIgnitionValues");
    CHECK(entries.at(1).originKind.empty());
}

// Mutation: drop the form's key, so an update reloads it and throws away what is being typed.
TEST_CASE("a_chat_update_reaches_the_fields_and_keeps_what_a_person_is_typing", "[lims][ignition][chat]") {
    Rig rig;
    rig.add();
    REQUIRE(rig.hasTest());
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_after"), "7");
    rig.scriptCall("ignition__RecordIgnitionValues",
                   R"({"id":1,"container":{"num":100,"den":1,"dp":3},"before":{"num":299,"den":1,"dp":3}})",
                   "Recorded.");
    rig.say("container 100, before 299");
    REQUIRE(
        rig.pump([&] { return rig.field("container").starts_with("100") && rig.field("before").starts_with("299"); }));
    CHECK(rig.field("after") == "7");
}

// Mutation: leave a saved field counted as an edit -> the chat's 200 reaches the result and not the field.
TEST_CASE("a_chat_update_reaches_a_field_that_was_typed_and_saved", "[lims][ignition][chat]") {
    Rig rig;
    rig.add();
    REQUIRE(rig.hasTest());
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_container"), "100");
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_before"), "299");
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_after"), "223");
    REQUIRE(rig.saveForm());
    REQUIRE(rig.pump([&] { return rig.showsText("Result: -0.1206"); }));
    rig.scriptCall("ignition__RecordIgnitionValues", R"({"id":1,"after":{"num":200,"den":1,"dp":3}})", "Recorded.");
    rig.say("change the after mass of test 1 to 200");
    CHECK(rig.pump([&] { return rig.field("after").starts_with("200"); }));
}

// Mutation: send the screen a double, which the UI refuses: the row goes stale and the query reports an error.
TEST_CASE("a_mass_with_a_fraction_reaches_the_screen", "[lims][ignition]") {
    Rig rig;
    rig.add();
    REQUIRE(rig.hasTest());
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_container"), "12.5");
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_before"), "99.25");
    rig.backend.edit(*rig.backend.find("TextInput", "testId", "field_after"), "80.5");
    REQUIRE(rig.saveForm());
    // ((99.25 - 80.5) - 12.5) / (99.25 - 12.5) = 6.25 / 86.75
    CHECK(rig.pump([&] { return rig.showsText("Result: 0.072"); }));
    auto const failure = rig.backend.find("Text", "testId", "ignition_error");
    REQUIRE(failure.has_value());
    CHECK(rig.backend.prop(*failure, "text").empty());
}
