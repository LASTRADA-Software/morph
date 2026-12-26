// SPDX-License-Identifier: Apache-2.0
//
// The client's offline queue (spec 5 §5, `"offline": "queue"`): a queued call the server cannot be reached for is held
// and its caller stays pending; replay re-sends the held calls in order and settles each caller with its replay.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/wire.hpp>
#include <morph/ui/queueing_dispatcher.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace {

using morph::ui::CallOptions;
using morph::ui::QueueingDispatcher;
using morph::ui::testing::ScriptedDispatcher;

CallOptions const kQueued{.evaluate = false, .queueOffline = true, .stop = {}};

/// What became of one call: still pending, answered, or failed.
struct Outcome {
    std::optional<std::string> reply;
    std::optional<std::string> failure;
};

struct Rig {
    morph::testing::StepExecutor owner;
    ScriptedDispatcher scripted{owner};
    QueueingDispatcher queueing{scripted, &owner};
    std::shared_ptr<morph::ui::ModelChannel> channel =
        queueing.bind("Kanban_BoardModel", morph::bridge::BindSharing::Private, "");
    std::vector<std::shared_ptr<Outcome>> outcomes;

    /// Sends @p action with @p options, recording what becomes of it.
    std::shared_ptr<Outcome> send(std::string const& action, CallOptions options = kQueued) {
        auto outcome = std::make_shared<Outcome>();
        channel->execute(action, "{}", options)
            .then([outcome](std::string const& reply) { outcome->reply = reply; })
            .onError([outcome](std::exception_ptr const& error) {
                outcome->failure = morph::ui::detail::failureText(error);
            });
        owner.runAll();
        return outcome;
    }

    /// The server cannot be reached for call @p index.
    void unreachable(std::size_t index) {
        scripted.calls.at(index).answered = true;
        scripted.calls.at(index).promise.reject(std::make_exception_ptr(morph::backend::DisconnectedError{}));
        owner.runAll();
    }

    void reply(std::size_t index, std::string json) {
        scripted.reply(index, std::move(json));
        owner.runAll();
    }

    void replay() {
        queueing.replay();
        owner.runAll();
    }
};

}  // namespace

// Mutation: reject the caller on DisconnectedError (the mutation fails at once instead of waiting for its replay).
TEST_CASE("QueueingDispatcher holds a queued call the server cannot be reached for, and settles it on replay",
          "[ui][offline]") {
    Rig rig;
    auto const moved = rig.send("MoveTaskPosition");
    rig.unreachable(0);
    CHECK_FALSE(moved->reply.has_value());
    CHECK_FALSE(moved->failure.has_value());
    CHECK(rig.queueing.held() == 1);

    rig.replay();
    REQUIRE(rig.scripted.calls.size() == 2);
    CHECK(rig.scripted.calls.at(1).action == "MoveTaskPosition");
    rig.reply(1, R"({"ok":true})");
    CHECK(moved->reply == R"({"ok":true})");
    CHECK(rig.queueing.held() == 0);
}

// Mutation: send a call made while others are held straight away (it overtakes them).
TEST_CASE("QueueingDispatcher keeps the order: a call behind a held one waits, and replays after it",
          "[ui][offline]") {
    Rig rig;
    auto const first = rig.send("MoveTaskPosition");
    rig.unreachable(0);
    auto const second = rig.send("AddComment");
    CHECK(rig.scripted.calls.size() == 1);
    CHECK(rig.queueing.held() == 2);

    rig.replay();
    REQUIRE(rig.scripted.calls.size() == 2);
    CHECK(rig.scripted.calls.at(1).action == "MoveTaskPosition");
    rig.reply(1, "1");
    REQUIRE(rig.scripted.calls.size() == 3);
    CHECK(rig.scripted.calls.at(2).action == "AddComment");
    rig.reply(2, "2");
    CHECK(first->reply == "1");
    CHECK(second->reply == "2");
}

// Mutation: drop a call whose replay is still unreachable (it is lost instead of retried).
TEST_CASE("QueueingDispatcher keeps a call whose replay still cannot reach the server, and the calls behind it",
          "[ui][offline]") {
    Rig rig;
    auto const first = rig.send("MoveTaskPosition");
    rig.unreachable(0);
    auto const second = rig.send("AddComment");
    rig.replay();
    rig.unreachable(1);
    CHECK(rig.queueing.held() == 2);
    CHECK(rig.scripted.calls.size() == 2);

    rig.replay();
    REQUIRE(rig.scripted.calls.size() == 3);
    CHECK(rig.scripted.calls.at(2).action == "MoveTaskPosition");
    rig.reply(2, "1");
    rig.reply(3, "2");
    CHECK(first->reply == "1");
    CHECK(second->reply == "2");
}

// Mutation: hold a replay the server refused (onError never runs, and the queue never drains).
TEST_CASE("QueueingDispatcher fails a caller whose replay the server refuses, and replays the next", "[ui][offline]") {
    Rig rig;
    auto const refused = rig.send("MoveTaskPosition");
    rig.unreachable(0);
    auto const next = rig.send("AddComment");
    rig.replay();
    rig.scripted.fail(1, "conflict", "the column is full");
    rig.owner.runAll();
    CHECK(refused->failure.has_value());
    REQUIRE(rig.scripted.calls.size() == 3);
    rig.reply(2, "2");
    CHECK(next->reply == "2");
    CHECK(rig.queueing.held() == 0);
}

// Mutation: hold every call that cannot reach the server, queued or not.
TEST_CASE("QueueingDispatcher never holds a call that does not ask to be queued", "[ui][offline]") {
    Rig rig;
    auto const plain = rig.send("GetBoardState", CallOptions{});
    rig.unreachable(0);
    CHECK(plain->failure.has_value());
    CHECK(rig.queueing.held() == 0);
}

namespace {

// A mutation sent through the offline queue: its pending flag, and what its success and its error set.
constexpr char const* kQueuedDocument = R"({
  "vocab": "ui/1", "id": "queued",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "outcome": { "init": "none" } },
  "mutations": { "attach": { "model": "sample", "action": "Lims_Attach", "body": { "obj": { "kind": "csv" } },
                             "offline": "queue",
                             "onSuccess": [ { "set": "outcome", "value": "saved" } ],
                             "onError": [ { "set": "outcome", "value": "refused" } ] } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "attach", "label": "attach", "onClick": { "run": "attach" } },
    { "kind": "text", "testId": "pending", "text": { "fn": "format", "args": [ "{0}", { "pending": "attach" } ] } },
    { "kind": "text", "testId": "outcome", "text": { "ref": "outcome" } } ] } })";

/// A document on an interpreter whose calls go through the offline queue.
struct QueuedScreen {
    morph::ui::testing::Harness h;
    QueueingDispatcher queueing{h.dispatcher, &h.owner};
    morph::ui::Interpreter interpreter{h.session, queueing, morph::ui::InterpreterOptions{.host = &h.host}};
    std::unique_ptr<morph::ui::Screen> screen;

    QueuedScreen() {
        auto mounted = interpreter.mount(
            morph::ui::testing::loadOrFail(kQueuedDocument, morph::ui::testing::corpusCatalog()), {}, h.backend);
        REQUIRE(mounted);
        screen = std::move(*mounted);
        h.settle();
    }

    /// Runs the mutation, which the server cannot be reached for.
    void runOffline() {
        h.backend.click(h.backend.find("Button", "testId", "attach").value());
        h.settle();
        REQUIRE(h.dispatcher.calls.size() == 1);
        h.dispatcher.calls.at(0).answered = true;
        h.dispatcher.calls.at(0).promise.reject(std::make_exception_ptr(morph::backend::DisconnectedError{}));
        h.settle();
    }

    /// Runs the mutation, whose connection drops after it was sent.
    void runDroppedAfterSend() {
        h.backend.click(h.backend.find("Button", "testId", "attach").value());
        h.settle();
        REQUIRE(h.dispatcher.calls.size() == 1);
        h.dispatcher.calls.at(0).answered = true;
        h.dispatcher.calls.at(0).promise.reject(std::make_exception_ptr(morph::backend::DisconnectedAfterSendError{}));
        h.settle();
    }
};

}  // namespace

// Mutation: settle the caller when its call cannot reach the server (pending drops and onError runs at once).
TEST_CASE("an offline-queued mutation stays pending until its replay, then runs onSuccess", "[ui][offline]") {
    QueuedScreen queued;
    queued.runOffline();
    CHECK(queued.h.text("pending") == "true");
    CHECK(queued.h.text("outcome") == "none");
    queued.queueing.replay();
    queued.h.settle();
    REQUIRE(queued.h.dispatcher.calls.size() == 2);
    queued.h.reply(1, "{}");
    CHECK(queued.h.text("pending") == "false");
    CHECK(queued.h.text("outcome") == "saved");
}

// Mutation: hold a call whose connection dropped after it was sent (pending stays true, and a replay sends it again).
TEST_CASE("an offline-queued mutation whose connection drops after it was sent runs onError and is not replayed",
          "[ui][offline]") {
    QueuedScreen queued;
    queued.runDroppedAfterSend();
    CHECK(queued.h.text("pending") == "false");
    CHECK(queued.h.text("outcome") == "refused");
    CHECK(queued.queueing.held() == 0);
    queued.queueing.replay();
    queued.h.settle();
    CHECK(queued.h.dispatcher.calls.size() == 1);
}

// Mutation: resolve the caller of a refused replay (onError never runs).
TEST_CASE("an offline-queued mutation whose replay the server refuses runs onError", "[ui][offline]") {
    QueuedScreen queued;
    queued.runOffline();
    queued.queueing.replay();
    queued.h.settle();
    REQUIRE(queued.h.dispatcher.calls.size() == 2);
    queued.h.fail(1, "conflict");
    CHECK(queued.h.text("pending") == "false");
    CHECK(queued.h.text("outcome") == "refused");
}

namespace {

/// A dispatcher whose channels run the test's script, one step per call: each returns a completion or throws.
class SteppedDispatcher final : public morph::ui::Dispatcher {
public:
    using Reply = morph::async::Completion<std::string>;
    using Step = std::function<Reply(std::string const& action)>;

    explicit SteppedDispatcher(morph::exec::IExecutor& owner) : _owner{&owner} {}

    [[nodiscard]] std::shared_ptr<morph::ui::ModelChannel> bind(std::string const& /*typeId*/,
                                                                morph::bridge::BindSharing /*sharing*/,
                                                                std::string const& /*instanceKey*/) override {
        return std::make_shared<Channel>(*this);
    }

    /// A step that answers with @p json.
    [[nodiscard]] Step answers(std::string json) const {
        return [owner = _owner, json = std::move(json)](std::string const& /*action*/) {
            auto [completion, promise] = Reply::makeSettleable(owner);
            promise.resolve(json);
            return std::move(completion);
        };
    }
    /// A step whose completion fails: the server cannot be reached.
    [[nodiscard]] Step unreachable() const {
        return [owner = _owner](std::string const& /*action*/) {
            auto [completion, promise] = Reply::makeSettleable(owner);
            promise.reject(std::make_exception_ptr(morph::backend::DisconnectedError{}));
            return std::move(completion);
        };
    }
    /// A step whose completion fails after the call was sent: the server may have applied it.
    [[nodiscard]] Step droppedAfterSend() const {
        return [owner = _owner](std::string const& /*action*/) {
            auto [completion, promise] = Reply::makeSettleable(owner);
            promise.reject(std::make_exception_ptr(morph::backend::DisconnectedAfterSendError{}));
            return std::move(completion);
        };
    }
    /// A step that throws @p error instead of returning.
    template <typename Error>
    [[nodiscard]] static Step throws(Error const& error) {
        return [error](std::string const& /*action*/) -> Reply { throw error; };
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): a test double the test steers directly.
    std::deque<Step> steps;
    std::vector<std::string> sent;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    class Channel final : public morph::ui::ModelChannel {
    public:
        explicit Channel(SteppedDispatcher& of) : _of{&of} {}
        [[nodiscard]] Reply execute(std::string const& actionId, std::string const& /*bodyJson*/,
                                    CallOptions /*options*/) override {
            _of->sent.push_back(actionId);
            if (_of->steps.empty()) {
                throw std::logic_error{"no step for " + actionId};
            }
            Step const step = std::move(_of->steps.front());
            _of->steps.pop_front();
            return step(actionId);
        }

    private:
        SteppedDispatcher* _of;
    };

    morph::exec::IExecutor* _owner;
};

struct SteppedRig {
    morph::testing::StepExecutor owner;
    SteppedDispatcher inner{owner};
    QueueingDispatcher queueing{inner, &owner};
    std::shared_ptr<morph::ui::ModelChannel> channel =
        queueing.bind("Kanban_BoardModel", morph::bridge::BindSharing::Private, "");

    std::shared_ptr<Outcome> send(std::string const& action) {
        auto outcome = std::make_shared<Outcome>();
        channel->execute(action, "{}", kQueued)
            .then([outcome](std::string const& reply) { outcome->reply = reply; })
            .onError([outcome](std::exception_ptr const& error) {
                outcome->failure = morph::ui::detail::failureText(error);
            });
        owner.runAll();
        return outcome;
    }
    void replay() {
        queueing.replay();
        owner.runAll();
    }
};

}  // namespace

// Mutation: call the channel without `callHost` in `State::next` (the first call never settles, the second is never
// sent and a later replay does nothing).
TEST_CASE("QueueingDispatcher fails a caller whose replay throws, and replays the calls behind it", "[ui][offline]") {
    SteppedRig rig;
    rig.inner.steps.push_back(rig.inner.unreachable());
    auto const first = rig.send("MoveTaskPosition");
    auto const second = rig.send("AddComment");
    REQUIRE(rig.queueing.held() == 2);

    rig.inner.steps.push_back(SteppedDispatcher::throws(std::runtime_error{"the action is not registered"}));
    rig.inner.steps.push_back(rig.inner.answers("2"));
    rig.replay();
    CHECK(first->failure == "the action is not registered");
    CHECK(second->reply == "2");
    CHECK(rig.queueing.held() == 0);

    // The queue is as it was before anything was held: the next call is tried at once, and can be held and replayed.
    rig.inner.steps.push_back(rig.inner.unreachable());
    auto const third = rig.send("Archive");
    CHECK(rig.queueing.held() == 1);
    rig.inner.steps.push_back(rig.inner.answers("3"));
    rig.replay();
    CHECK(third->reply == "3");
    CHECK(rig.inner.sent ==
          std::vector<std::string>{"MoveTaskPosition", "MoveTaskPosition", "AddComment", "Archive", "Archive"});
}

// A throw is a failure of the call like any other, so the one that says "unreachable" holds it.
TEST_CASE("QueueingDispatcher keeps a call whose replay throws that the server cannot be reached", "[ui][offline]") {
    SteppedRig rig;
    rig.inner.steps.push_back(SteppedDispatcher::throws(morph::backend::DisconnectedError{}));
    auto const held = rig.send("MoveTaskPosition");
    CHECK(rig.queueing.held() == 1);
    CHECK_FALSE(held->failure.has_value());

    rig.inner.steps.push_back(SteppedDispatcher::throws(morph::backend::DisconnectedError{}));
    rig.replay();
    CHECK(rig.queueing.held() == 1);
    CHECK_FALSE(held->failure.has_value());

    rig.inner.steps.push_back(rig.inner.answers("1"));
    rig.replay();
    CHECK(held->reply == "1");
    CHECK(rig.queueing.held() == 0);
}

TEST_CASE("QueueingDispatcher tells the caller of a first send that throws through its completion", "[ui][offline]") {
    SteppedRig rig;
    rig.inner.steps.push_back(SteppedDispatcher::throws(std::runtime_error{"refused"}));
    auto const refused = rig.send("MoveTaskPosition");
    CHECK(refused->failure == "refused");
    CHECK(rig.queueing.held() == 0);
}

// Mutation: let the observer's throw out of `changed` (the held call's reply is lost with it).
TEST_CASE("QueueingDispatcher settles and goes on when the held-count observer throws", "[ui][offline]") {
    morph::log::ScopedLoggerOverride const quiet{[](morph::log::LogLevel, std::string_view) {}};
    SteppedRig rig;
    std::vector<std::size_t> told;
    rig.queueing.setOnHeld([&told](std::size_t held) {
        told.push_back(held);
        if (held == 1) {
            throw std::runtime_error{"the indicator is gone"};
        }
        throw 7;
    });
    rig.inner.steps.push_back(rig.inner.unreachable());
    auto const first = rig.send("MoveTaskPosition");
    auto const second = rig.send("AddComment");
    rig.inner.steps.push_back(rig.inner.answers("1"));
    rig.inner.steps.push_back(rig.inner.answers("2"));
    rig.replay();
    CHECK(first->reply == "1");
    CHECK(second->reply == "2");
    CHECK(told == std::vector<std::size_t>{1, 2, 1, 0});
}

// Mutation: treat DisconnectedAfterSendError as offline (the call is held, and a replay sends it a second time).
TEST_CASE("QueueingDispatcher fails, never holds, a queued call whose connection drops after it was sent",
          "[ui][offline]") {
    SteppedRig rig;
    rig.inner.steps.push_back(rig.inner.droppedAfterSend());
    auto const dropped = rig.send("MoveTaskPosition");
    CHECK(dropped->failure == morph::backend::DisconnectedAfterSendError{}.what());
    CHECK(rig.queueing.held() == 0);

    // Thrown from the channel instead of rejected, it means the same.
    rig.inner.steps.push_back(SteppedDispatcher::throws(morph::backend::DisconnectedAfterSendError{}));
    auto const thrown = rig.send("AddComment");
    CHECK(thrown->failure == morph::backend::DisconnectedAfterSendError{}.what());
    CHECK(rig.queueing.held() == 0);

    rig.replay();
    CHECK(rig.inner.sent == std::vector<std::string>{"MoveTaskPosition", "AddComment"});
}

// Mutation: keep a replay whose connection drops after it was sent at the front (it is sent again on the next
// replay, and the calls behind it wait).
TEST_CASE("QueueingDispatcher fails a replay whose connection drops after it was sent, and replays the next",
          "[ui][offline]") {
    SteppedRig rig;
    rig.inner.steps.push_back(rig.inner.unreachable());
    auto const first = rig.send("MoveTaskPosition");
    auto const second = rig.send("AddComment");
    REQUIRE(rig.queueing.held() == 2);

    rig.inner.steps.push_back(rig.inner.droppedAfterSend());
    rig.inner.steps.push_back(rig.inner.answers("2"));
    rig.replay();
    CHECK(first->failure == morph::backend::DisconnectedAfterSendError{}.what());
    CHECK(second->reply == "2");
    CHECK(rig.queueing.held() == 0);

    rig.replay();
    CHECK(rig.inner.sent == std::vector<std::string>{"MoveTaskPosition", "MoveTaskPosition", "AddComment"});
}

// A change of the principal, crossed with where the call is: held, its first send under way, its replay under way.
// Mutation: keep the held calls (the next replay sends them for the new principal).
TEST_CASE("QueueingDispatcher never sends a held call for another principal than the one who made it",
          "[ui][offline]") {
    constexpr std::string_view kNotSent = "This change was made offline by another user, and was not sent.";
    SECTION("held: every call is refused in order, and nothing is replayed") {
        Rig rig;
        std::vector<std::size_t> counts;
        rig.queueing.setOnHeld([&counts](std::size_t held) { counts.push_back(held); });
        auto const first = rig.send("MoveTaskPosition");
        rig.unreachable(0);
        auto const second = rig.send("AddComment");
        rig.queueing.principalChanged();
        rig.owner.runAll();
        CHECK(first->failure == kNotSent);
        CHECK(second->failure == kNotSent);
        CHECK(counts == std::vector<std::size_t>{1, 2, 0});
        rig.replay();
        CHECK(rig.scripted.calls.size() == 1);
        // The new principal's own calls are held as before.
        auto const later = rig.send("AddComment");
        rig.unreachable(1);
        CHECK_FALSE(later->failure.has_value());
        CHECK(rig.queueing.held() == 1);
    }
    SECTION("the first send is under way and does not reach the server: it is refused, not held") {
        Rig rig;
        auto const moved = rig.send("MoveTaskPosition");
        rig.queueing.principalChanged();
        rig.unreachable(0);
        CHECK(moved->failure == kNotSent);
        CHECK(rig.queueing.held() == 0);
    }
    SECTION("the replay is under way: its reply settles it, and the call behind it is refused") {
        Rig rig;
        auto const first = rig.send("MoveTaskPosition");
        rig.unreachable(0);
        auto const second = rig.send("AddComment");
        rig.replay();
        rig.queueing.principalChanged();
        rig.owner.runAll();
        CHECK(second->failure == kNotSent);
        CHECK_FALSE(first->failure.has_value());
        rig.reply(1, "1");
        CHECK(first->reply == "1");
        CHECK(rig.scripted.calls.size() == 2);
    }
    SECTION("the replay is under way and does not reach the server: it is refused") {
        Rig rig;
        auto const moved = rig.send("MoveTaskPosition");
        rig.unreachable(0);
        rig.replay();
        rig.queueing.principalChanged();
        rig.unreachable(1);
        CHECK(moved->failure == kNotSent);
        CHECK(rig.queueing.held() == 0);
        rig.replay();
        CHECK(rig.scripted.calls.size() == 2);
    }
}

// Mutation: hold only what the connection failed (a server that is only busy at the moment loses the change).
TEST_CASE("QueueingDispatcher keeps a call the server refused before running it, and the calls behind it",
          "[ui][offline]") {
    auto const refused = [](Rig& rig, std::size_t index, std::string const& message) {
        rig.scripted.calls.at(index).answered = true;
        rig.scripted.calls.at(index).promise.reject(morph::wire::executeFailure(morph::wire::makeErr(message)));
        rig.owner.runAll();
    };
    for (std::string const message : {"server busy", "rate limited", "server shutting down"}) {
        CAPTURE(message);
        Rig rig;
        auto const first = rig.send("MoveTaskPosition");
        rig.unreachable(0);
        auto const second = rig.send("AddComment");
        rig.replay();
        refused(rig, 1, message);
        CHECK(rig.queueing.held() == 2);
        CHECK(rig.scripted.calls.size() == 2);
        CHECK_FALSE(first->failure.has_value());
        rig.replay();
        REQUIRE(rig.scripted.calls.size() == 3);
        rig.reply(2, "1");
        rig.reply(3, "2");
        CHECK(first->reply == "1");
        CHECK(second->reply == "2");
    }
    // Any other failure is an answer to the call.
    Rig rig;
    auto const sent = rig.send("MoveTaskPosition");
    refused(rig, 0, "the task is gone");
    CHECK(sent->failure == "the task is gone");
    CHECK(rig.queueing.held() == 0);
}
