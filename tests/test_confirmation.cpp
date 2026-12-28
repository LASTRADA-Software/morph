// SPDX-License-Identifier: Apache-2.0

// Two-step confirmations: an action asks, the caller answers, and the same call is sent again with the answer beside
// its payload. Each case names the rule of docs/spec/core/confirmations.md it holds.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <core/async/Task.hpp>
#include <cstddef>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/confirmation.hpp>
#include <morph/core/confirmed_call.hpp>
#include <morph/core/coroutine.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/journal/journal.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/confirming_dispatcher.hpp>
#include <morph/ui/expression.hpp>
#include <morph/ui/shell_parts_model.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "test_support.hpp"
#include "ui_interpreter_support.hpp"

namespace confirmation_test {

/// Removes a batch: asks what to do with its samples, and whether to tell the customer when they go too.
struct Remove {
    std::string batch;
};
/// The same first question from a Task handler.
struct RemoveLater {
    std::string batch;
};
/// Asks another question on every attempt.
struct Nag {};
struct Removed {
    std::string how;
    int runs = 0;
};

inline morph::model::Question samples(std::string const& batch) {
    return {.id = "samples",
            .code = "stock.samples",
            .args = {{.name = "batch", .value = batch}},
            .answers = {"keep", "remove"},
            .suggested = "keep",
            .message = "batch " + batch + " has samples"};
}

struct Stock {
    int runs = 0;
    int asked = 0;
    std::vector<std::string> removed;

    Removed execute(Remove const& action) {
        ++runs;
        std::string how = morph::model::askUser(samples(action.batch));
        if (how == "remove") {
            how += "," + morph::model::askUser({.id = "tell",
                                                .code = "stock.tell",
                                                .args = {},
                                                .answers = {"yes", "no"},
                                                .suggested = {},
                                                .message = "tell the customer?"});
        }
        removed.push_back(action.batch + ":" + how);
        return {.how = how, .runs = runs};
    }
    core::async::Task<Removed> execute(RemoveLater action) {
        ++runs;
        co_return Removed{.how = morph::model::askUser(samples(action.batch)), .runs = runs};
    }
    Removed execute(Nag const& /*action*/) {
        auto const* const session = morph::session::current();
        auto const known = session != nullptr && session->answers ? session->answers->size() : 0;
        static_cast<void>(morph::model::askUser({.id = "nag." + std::to_string(known),
                                                 .code = "stock.nag",
                                                 .args = {},
                                                 .answers = {"ok"},
                                                 .suggested = {},
                                                 .message = "again?"}));
        return {};
    }
};

}  // namespace confirmation_test

BRIDGE_REGISTER_MODEL(confirmation_test::Stock, "T_ConfirmStock")
BRIDGE_REGISTER_ACTION(confirmation_test::Stock, confirmation_test::Remove, "T_ConfirmRemove")
BRIDGE_REGISTER_ACTION(confirmation_test::Stock, confirmation_test::RemoveLater, "T_ConfirmRemoveLater")
BRIDGE_REGISTER_ACTION(confirmation_test::Stock, confirmation_test::Nag, "T_ConfirmNag")

namespace {

namespace ct = confirmation_test;
using morph::model::ActionRefusal;
using morph::model::Answer;
using morph::model::Asker;
using morph::model::ConfirmationRequired;
using morph::model::Question;

/// One bridge over a backend in this process, or over the wire to a server in it.
struct Rig {
    explicit Rig(bool remote)
        : server{std::make_shared<morph::backend::RemoteServer>(pool, journaled())},
          bridge{remote ? std::unique_ptr<morph::backend::detail::IBackend>{std::make_unique<
                              morph::backend::SimulatedRemoteBackend>(*server)}
                        : std::make_unique<morph::backend::LocalBackend>(pool),
                 owner} {}

    /// A server that journals every instance.
    morph::backend::ServerConfig journaled() const {
        morph::backend::ServerConfig config;
        config.logProvider = [kept = log](std::string_view, std::string_view) { return kept; };
        return config;
    }

    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    std::shared_ptr<morph::journal::InMemoryActionLog> log =
        std::make_shared<morph::journal::InMemoryActionLog>(owner);
    std::shared_ptr<morph::backend::RemoteServer> server;
    morph::bridge::Bridge bridge;
};

/// Answers from a list by question id, and keeps what was asked.
struct Script {
    std::map<std::string, std::string, std::less<>> answers;
    std::vector<Question> asked;

    Asker asker() {
        return [this](Question const& question, Answer const& answer) {
            asked.push_back(question);
            auto const found = answers.find(question.id);
            answer(found == answers.end() ? std::nullopt : std::optional{found->second});
        };
    }
};

/// The code a completion is refused with; `ok` when it resolves, `other` for any other failure.
template <typename T>
std::string outcome(morph::exec::MainThreadExecutor& owner, morph::async::Completion<T> completion) {
    try {
        static_cast<void>(morph::testing::awaitValueOn(owner, std::move(completion)));
        return "ok";
    } catch (ActionRefusal const& refusal) {
        return refusal.code();
    } catch (std::exception const&) {
        return "other";
    }
}

}  // namespace

// Mutation: leave the question out of the wire's refusal (the remote half gets a plain refusal and asks nothing).
TEST_CASE("confirmation: each question is asked in turn, and the call runs again with every answer so far",
          "[confirmation]") {
    for (bool const remote : {false, true}) {
        INFO((remote ? "over the wire" : "in process"));
        Rig rig{remote};
        morph::bridge::BridgeHandler<ct::Stock> stock{rig.bridge, &rig.owner};
        Script script{.answers = {{"samples", "remove"}, {"tell", "yes"}}, .asked = {}};
        auto const done =
            morph::testing::awaitValueOn(rig.owner, stock.executeConfirmed(ct::Remove{.batch = "B7"}, script.asker()));
        CHECK(done.how == "remove,yes");
        CHECK(done.runs == 3);
        REQUIRE(script.asked.size() == 2);
        Question const& first = script.asked.front();
        CHECK(first.id == "samples");
        CHECK(first.code == "stock.samples");
        CHECK(first.args.front().value == "B7");
        CHECK(first.answers == std::vector<std::string>{"keep", "remove"});
        CHECK(first.suggested == "keep");
        CHECK(first.message == "batch B7 has samples");

        // The answers were that call's alone.
        CHECK(outcome(rig.owner, stock.execute(ct::Remove{.batch = "B8"})) == "stock.samples");
    }
}

TEST_CASE("confirmation: a Task handler asks as any other", "[confirmation]") {
    for (bool const remote : {false, true}) {
        INFO((remote ? "over the wire" : "in process"));
        Rig rig{remote};
        morph::bridge::BridgeHandler<ct::Stock> stock{rig.bridge, &rig.owner};
        Script script{.answers = {{"samples", "keep"}}, .asked = {}};
        CHECK(morph::testing::awaitValueOn(rig.owner,
                                           stock.executeConfirmed(ct::RemoveLater{.batch = "B7"}, script.asker()))
                  .how == "keep");
    }
}

TEST_CASE("confirmation: answers known beforehand spare the question, and one not allowed asks again",
          "[confirmation]") {
    for (bool const remote : {false, true}) {
        INFO((remote ? "over the wire" : "in process"));
        Rig rig{remote};
        morph::bridge::BridgeHandler<ct::Stock> stock{rig.bridge, &rig.owner};
        CHECK(outcome(rig.owner, stock.executeWithAnswers(ct::Remove{.batch = "B7"},
                                                          {{"samples", "keep"}, {"unasked", "x"}})) == "ok");
        CHECK(outcome(rig.owner, stock.executeWithAnswers(ct::Remove{.batch = "B7"}, {{"samples", "burn"}})) ==
              "stock.samples");
        Script script{.answers = {{"samples", "keep"}}, .asked = {}};
        CHECK(outcome(rig.owner, stock.executeConfirmed(ct::Remove{.batch = "B7"}, script.asker(),
                                                        {{"samples", "burn"}})) == "ok");
        CHECK(script.asked.size() == 1);
    }
}

// Mutation: resolve the call in ConfirmedCall::answered without an answer (the first check reads `ok`).
TEST_CASE("confirmation: no answer ends the call refused with the question, and only the first answer counts",
          "[confirmation]") {
    Rig rig{false};
    morph::bridge::BridgeHandler<ct::Stock> stock{rig.bridge, &rig.owner};
    Script silent;
    CHECK(outcome(rig.owner, stock.executeConfirmed(ct::Remove{.batch = "B7"}, silent.asker())) == "stock.samples");

    auto const twice = [](Question const&, Answer const& answer) {
        answer("keep");
        answer("remove");
        answer(std::nullopt);
    };
    CHECK(morph::testing::awaitValueOn(rig.owner, stock.executeConfirmed(ct::Remove{.batch = "B7"}, twice)).how ==
          "keep");

    Answer kept;
    auto const throwing = [&kept](Question const&, Answer answer) {
        kept = std::move(answer);
        throw std::runtime_error{"no dialog"};
    };
    CHECK(outcome(rig.owner, stock.executeConfirmed(ct::Remove{.batch = "B7"}, throwing)) == "other");
    kept("keep");  // Of no use any more.
}

// Mutation: drop the count in ConfirmedCall::failed and the size check in askUser (the call never settles).
TEST_CASE("confirmation: a call that asks without end is refused", "[confirmation]") {
    Rig rig{false};
    morph::bridge::BridgeHandler<ct::Stock> stock{rig.bridge, &rig.owner};
    std::size_t asked = 0;
    auto const patient = [&asked](Question const&, Answer const& answer) {
        ++asked;
        answer("ok");
    };
    CHECK(outcome(rig.owner, stock.executeConfirmed(ct::Nag{}, patient)) == "morph.confirm.tooMany");
    CHECK(asked == morph::model::kMaxQuestions);
}

TEST_CASE("confirmation: an answer after the handler is gone sends nothing", "[confirmation]") {
    Rig rig{false};
    auto stock = std::make_unique<morph::bridge::BridgeHandler<ct::Stock>>(rig.bridge, &rig.owner);
    Answer kept;
    std::exception_ptr failure;
    stock
        ->executeConfirmed(ct::Remove{.batch = "B7"},
                           [&kept](Question const&, Answer answer) { kept = std::move(answer); })
        .onError([&failure](std::exception_ptr const& error) { failure = error; });
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&kept] { return kept != nullptr; }));
    stock.reset();
    kept("keep");
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&failure] { return failure != nullptr; }));
    CHECK_THROWS_AS(std::rethrow_exception(failure), morph::backend::HandlerDestroyedError);
}

// Mutation: copy the pointer in Boxed's copy (a copied context answers for the one it was copied from).
TEST_CASE("confirmation: a copied context has its own answers", "[confirmation]") {
    morph::session::Context const none;
    CHECK_FALSE(none.answers.has_value());
    morph::session::Context first;
    first.answers = morph::session::Answers{{"samples", "keep"}};
    morph::session::Context second = first;
    second.answers->insert_or_assign("samples", "remove");
    CHECK(first.answers->at("samples") == "keep");
    CHECK(second.answers->at("samples") == "remove");
    second = none;
    CHECK_FALSE(second.answers.has_value());
    CHECK_THROWS_AS(second.answers.value(), std::bad_optional_access);
}

TEST_CASE("confirmation: a malformed question is a fault of the action", "[confirmation]") {
    auto const broken = [](auto change) {
        Question question = ct::samples("B7");
        change(question);
        return question;
    };
    CHECK_THROWS_AS(morph::model::askUser(broken([](Question& question) { question.id.clear(); })),
                    std::invalid_argument);
    CHECK_THROWS_AS(morph::model::askUser(broken([](Question& question) { question.code.clear(); })),
                    std::invalid_argument);
    CHECK_THROWS_AS(morph::model::askUser(broken([](Question& question) { question.answers.clear(); })),
                    std::invalid_argument);
    CHECK_THROWS_AS(morph::model::askUser(broken([](Question& question) { question.suggested = "burn"; })),
                    std::invalid_argument);
    // With no session at all, the question is asked.
    CHECK_THROWS_AS(morph::model::askUser(ct::samples("B7")), ConfirmationRequired);
}

// Mutation: leave the answers out of recordIfAttached, or out of replay's session (the replay throws the question).
TEST_CASE("confirmation: the journal keeps the answers, and replay gives them to the action", "[confirmation]") {
    Rig rig{true};
    // Only an instance with an identity is journaled.
    auto const binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "T_ConfirmStock";
    binding->contextKey = "shelf";
    binding->modelFactory = [] { return morph::model::detail::ModelFactory::create<ct::Stock>(); };
    morph::bridge::BridgeHandler<ct::Stock> stock{rig.bridge, &rig.owner, binding};
    Script script{.answers = {{"samples", "remove"}, {"tell", "no"}}, .asked = {}};
    CHECK(outcome(rig.owner, stock.executeConfirmed(ct::Remove{.batch = "B7"}, script.asker())) == "ok");
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&rig] { return rig.log->entries().size() >= 3; }));

    std::vector<morph::journal::LogEntry> const entries = rig.log->entries();
    REQUIRE(entries.size() == 3);
    CHECK(entries.at(0).answers.empty());
    REQUIRE(entries.at(2).answers.size() == 2);
    CHECK(entries.at(2).answers.at(0).question == "samples");
    CHECK(entries.at(2).answers.at(0).answer == "remove");
    auto const replayed = morph::journal::replay("T_ConfirmStock", entries, morph::model::detail::defaultRegistry(),
                                                 morph::model::detail::defaultDispatcher());
    CHECK(replayed->into<ct::Stock>().removed == std::vector<std::string>{"B7:remove,no"});
}

namespace {

namespace ui = morph::ui;

/// The failure an action's unanswered question arrives as.
std::exception_ptr question(std::string id) {
    Question asked = ct::samples("B7");
    asked.id = std::move(id);
    return std::make_exception_ptr(ConfirmationRequired{std::move(asked)});
}

/// A confirming dispatcher over scripted replies.
struct DispatcherRig {
    morph::testing::StepExecutor owner;
    ui::testing::ScriptedDispatcher scripted{owner};
    ui::ConfirmingDispatcher confirming{scripted, &owner};
    std::shared_ptr<ui::ModelChannel> channel =
        confirming.bind("T_ConfirmStock", morph::bridge::BindSharing::Private, "");
    std::vector<Answer> open;
    std::string settled;

    void listen() {
        confirming.setAsker([this](Question const&, Answer answer) { open.push_back(std::move(answer)); });
    }
    void send(ui::CallOptions options = {}) {
        settled.clear();
        channel->execute("T_ConfirmRemove", "{}", std::move(options))
            .then([this](std::string const& reply) { settled = reply; })
            .onError([this](std::exception_ptr const& error) {
                try {
                    std::rethrow_exception(error);
                } catch (ActionRefusal const& refusal) {
                    settled = refusal.code();
                }
            });
        owner.runAll();
    }
    void fail(std::string id) {
        scripted.calls.back().promise.reject(question(std::move(id)));
        owner.runAll();
    }
    void answer(std::optional<std::string> given) {
        Answer const last = open.back();
        last(std::move(given));
        owner.runAll();
    }
};

}  // namespace

TEST_CASE("confirming dispatcher: the caller waits for the last attempt, which carries every answer",
          "[confirmation][ui]") {
    DispatcherRig rig;
    rig.listen();
    rig.send({.evaluate = false, .queueOffline = true});
    rig.fail("one");
    CHECK(rig.settled.empty());
    rig.answer("keep");
    REQUIRE(rig.scripted.calls.size() == 2);
    rig.fail("two");
    rig.answer("remove");
    REQUIRE(rig.scripted.calls.size() == 3);
    CHECK(rig.scripted.calls.back().options.answers == morph::session::Answers{{"one", "keep"}, {"two", "remove"}});
    CHECK(rig.scripted.calls.back().options.queueOffline);
    CHECK(rig.settled.empty());
    rig.scripted.reply(2, "done");
    rig.owner.runAll();
    CHECK(rig.settled == "done");
}

TEST_CASE("confirming dispatcher: without an asker, and in an evaluation, the question is the failure",
          "[confirmation][ui]") {
    DispatcherRig rig;
    rig.send();
    rig.fail("one");
    CHECK(rig.settled == "stock.samples");
    rig.listen();
    rig.send({.evaluate = true});
    rig.fail("one");
    CHECK(rig.settled == "stock.samples");
    CHECK(rig.open.empty());
}

// Mutation: drop the era check in ConfirmingDispatcher (the second attempt is sent under the new principal).
TEST_CASE("confirming dispatcher: an answer is not sent for another principal", "[confirmation][ui]") {
    DispatcherRig rig;
    rig.listen();
    rig.send();
    rig.fail("one");
    rig.confirming.principalChanged();
    rig.answer("keep");
    CHECK(rig.scripted.calls.size() == 1);
    CHECK(rig.settled == ui::ConfirmingDispatcher::kPrincipalChangedCode);
    // The next call is the new principal's own.
    rig.send();
    rig.fail("one");
    rig.answer("keep");
    CHECK(rig.scripted.calls.size() == 3);
}

TEST_CASE("confirmation: a question is worded by the catalogue, with a general sentence for a code it lacks",
          "[confirmation][ui]") {
    ui::FormatContext format;
    format.locale = "de";
    Question const asked = ct::samples("B7");
    CHECK(ui::questionText(asked, format) == "Wie möchten Sie fortfahren?");
    CHECK(ui::answerText(asked, "keep", format) == "keep");
    CHECK(ui::answerText(asked, "yes", format) == "Ja");
    format.translations = [](std::string_view key, std::string_view) -> std::optional<std::string> {
        if (key == "stock.samples") {
            return "Charge {$batch} hat Proben.";
        }
        return key == "stock.samples.answer.keep" ? std::optional<std::string>{"Behalten"} : std::nullopt;
    };
    CHECK(ui::questionText(asked, format) == "Charge B7 hat Proben.");
    CHECK(ui::answerText(asked, "keep", format) == "Behalten");
}
