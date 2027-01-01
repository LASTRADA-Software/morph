// SPDX-License-Identifier: Apache-2.0
//
// The client's side of a chat: what it sends, what it shows, and how it recovers what an event lost.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/chat/client.hpp>
#include <morph/ui/chat/panel.hpp>
#include <morph/ui/chat/protocol.hpp>
#include <morph/ui/host_vocabulary.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/service_client.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ui = morph::ui;
namespace chat = morph::ui::chat;
namespace wire = morph::wire;

namespace {

struct FakeExchange {
    struct Sent {
        wire::Envelope request;
        std::function<void(ui::ExchangeReply)> done;
    };
    std::vector<Sent> sent;

    ui::Exchange exchange() {
        return [this](wire::Envelope request, std::function<void(ui::ExchangeReply)> done) {
            sent.push_back({.request = std::move(request), .done = std::move(done)});
        };
    }

    [[nodiscard]] std::size_t count(std::string_view kind) const {
        std::size_t found = 0;
        for (Sent const& one : sent) {
            found += one.request.kind == kind ? 1U : 0U;
        }
        return found;
    }

    // Answers the oldest unanswered envelope of @p kind.
    void answer(std::string_view kind, ui::ExchangeReply const& reply) {
        for (Sent& one : sent) {
            if (one.request.kind == kind && one.done) {
                auto const done = std::exchange(one.done, nullptr);
                done(reply);
                return;
            }
        }
        FAIL("nothing to answer of kind " << kind);
    }

    void ok(std::string_view kind, std::string body = {}) { answer(kind, wire::makeOk(0, std::move(body))); }
};

wire::EventBody eventOf(chat::TurnEvent const& event) {
    return {.topic = std::string{chat::kChatTopic}, .payload = glz::raw_json{chat::writeMessage(event)}};
}

chat::TurnRequest turnOn(std::string screen, std::string identity, std::string text) {
    chat::TurnRequest request;
    request.screenId = std::move(screen);
    request.identity = std::move(identity);
    request.text = std::move(text);
    return request;
}

std::string stateOf(std::uint64_t id, chat::TurnStatus status, std::string text, std::uint64_t seq = 0,
                    std::string error = {}) {
    chat::TurnState state;
    state.turnId = id;
    state.status = status;
    state.text = std::move(text);
    state.seq = seq;
    state.error = std::move(error);
    return chat::writeMessage(state);
}

struct Rig {
    FakeExchange fakeExchange;
    int changes = 0;
    morph::session::Context session{.principal = "alice", .token = "t", .requestId = {}, .locale = {}, .metadata = {}};
    chat::ChatClient client{fakeExchange.exchange(), [this] { return session; }, [this] { ++changes; }};

    // A turn accepted as id 7, with its first state read still unanswered.
    void started() {
        client.send(turnOn("s", "1", "hello"));
        fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 7}));
    }

    [[nodiscard]] std::vector<std::string> shown() const {
        std::vector<std::string> out;
        for (chat::ChatClient::Entry const& entry : client.entries()) {
            out.push_back(entry.kind + ":" + entry.text);
        }
        return out;
    }
};

using Shown = std::vector<std::string>;

}  // namespace

TEST_CASE("the_probe_finds_a_chat_or_not", "[chat][client]") {
    Rig rig;
    CHECK_FALSE(rig.client.available());
    rig.client.probe();
    REQUIRE(rig.fakeExchange.sent.back().request.kind == chat::kStateKind);
    CHECK(rig.fakeExchange.sent.back().request.session.token == "t");
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(chat::TurnState{}));
    CHECK(rig.client.available());
    CHECK(rig.changes > 0);

    rig.client.probe();
    rig.fakeExchange.answer(chat::kStateKind, wire::makeErr("unknown envelope kind: ui-chat-state", 0));
    CHECK_FALSE(rig.client.available());
    CHECK(rig.client.entries().empty());

    rig.client.probe();
    rig.fakeExchange.answer(chat::kStateKind, std::unexpected(std::string{"not delivered"}));
    CHECK_FALSE(rig.client.available());
}

TEST_CASE("sending_shows_the_words_and_carries_the_session", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    CHECK(rig.shown() == Shown{"user:hello"});
    CHECK(rig.client.running());
    auto const& sent = rig.fakeExchange.sent.back().request;
    CHECK(sent.kind == chat::kTurnKind);
    CHECK(sent.session.token == "t");
    auto const body = chat::readTurnRequest(sent.body);
    REQUIRE(body.has_value());
    CHECK(body->text == "hello");
}

TEST_CASE("a_refused_turn_says_why_and_stops", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    rig.fakeExchange.answer(chat::kTurnKind, wire::makeErr("too many turns are running", 0));
    CHECK(rig.shown() == Shown{"user:hello", "error:too many turns are running"});
    CHECK_FALSE(rig.client.running());
}

TEST_CASE("text_events_build_the_reply_in_order", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 2, .kind = "text", .text = "lo"}));
    // An older event than one already applied is dropped.
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 1, .kind = "text", .text = "hel"}));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:lo"});
    // Another turn's event is dropped.
    rig.client.deliverEvent(eventOf({.turnId = 8, .seq = 3, .kind = "text", .text = "x"}));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:lo"});
    // A tool call after the text is shown after it, in the order the turn made them.
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 3, .kind = "tool", .text = "lab__Add"}));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:lo", "tool:lab__Add"});
}

TEST_CASE("a_tool_event_carries_its_arguments_and_outcome_and_a_new_round_starts_a_new_text", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 1, .kind = "text", .text = "Adding it."}));
    rig.client.deliverEvent(eventOf({.turnId = 7,
                                     .seq = 2,
                                     .kind = "tool",
                                     .text = "lab__Add",
                                     .arguments = R"({"text":"hi"})",
                                     .ok = true,
                                     .newRound = false}));
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 3, .kind = "text", .text = "All ", .newRound = true}));
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 4, .kind = "text", .text = "done"}));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:Adding it.", "tool:lab__Add", "assistant:All done"});
    auto const& entries = rig.client.entries();
    REQUIRE(entries.size() == 4);
    CHECK(entries.at(2).arguments == R"({"text":"hi"})");
    CHECK(entries.at(2).ok);
    CHECK(entries.at(1).arguments.empty());
}

TEST_CASE("a_state_with_parts_is_shown_in_the_order_the_turn_made_them", "[chat][client]") {
    Rig rig;
    rig.started();
    chat::TurnState state;
    state.turnId = 7;
    state.status = chat::TurnStatus::Done;
    state.text = "first\n\nsecond";
    state.steps.push_back({.name = "lab__Add", .ok = false, .message = "refused", .arguments = "{}"});
    state.parts.push_back({.kind = "text", .text = "first", .step = {}});
    state.parts.push_back({.kind = "tool", .text = {}, .step = state.steps.front()});
    state.parts.push_back({.kind = "text", .text = "second", .step = {}});
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(state));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:first", "tool:lab__Add", "assistant:second"});
    CHECK_FALSE(rig.client.entries().at(2).ok);
    CHECK(rig.client.entries().at(2).arguments == "{}");
}

TEST_CASE("the_final_state_replaces_what_events_built", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 1, .kind = "text", .text = "partial"}));
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 2, .kind = "done", .text = ""}));
    CHECK(rig.client.running());
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "the whole reply", 2));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown() == Shown{"user:hello", "assistant:the whole reply"});
}

TEST_CASE("an_event_already_in_the_state_is_not_applied_twice", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Running, "abc", 3));
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 3, .kind = "text", .text = "c"}));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:abc"});
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 4, .kind = "text", .text = "d"}));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:abcd"});
}

TEST_CASE("a_failed_turn_shows_its_reason", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Failed, "so far", 1, "the limit"));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown() == Shown{"user:hello", "assistant:so far", "error:the limit"});
}

TEST_CASE("a_resync_recovers_a_lost_end", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Running, "", 0));
    std::size_t const before = rig.fakeExchange.count(chat::kStateKind);
    rig.client.deliverEvent({.topic = std::string{wire::kResyncTopic}, .payload = glz::raw_json{"{}"}});
    REQUIRE(rig.fakeExchange.count(chat::kStateKind) == before + 1);
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "finished", 5));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown() == Shown{"user:hello", "assistant:finished"});
}

TEST_CASE("a_second_send_while_running_is_refused", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.send(turnOn("s", "1", "again"));
    CHECK(rig.fakeExchange.count(chat::kTurnKind) == 1);
    CHECK(rig.shown() == Shown{"user:hello"});
}

TEST_CASE("switching_conversation_keeps_the_running_turn_in_its_own", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.selectConversation("s", "2");
    CHECK(rig.client.entries().empty());
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 1, .kind = "text", .text = "for one"}));
    CHECK(rig.client.entries().empty());
    rig.client.selectConversation("s", "1");
    CHECK(rig.shown() == Shown{"user:hello", "assistant:for one"});
}

TEST_CASE("another_topic_is_ignored", "[chat][client]") {
    Rig rig;
    rig.started();
    std::size_t const sent = rig.fakeExchange.sent.size();
    rig.client.deliverEvent({.topic = std::string{wire::kChangesTopic}, .payload = glz::raw_json{"{}"}});
    CHECK(rig.fakeExchange.sent.size() == sent);
    CHECK(rig.shown() == Shown{"user:hello"});
}

TEST_CASE("a_malformed_event_is_ignored", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.deliverEvent({.topic = std::string{chat::kChatTopic}, .payload = glz::raw_json{"[1]"}});
    CHECK(rig.shown() == Shown{"user:hello"});
}

TEST_CASE("cancel_asks_the_server_and_reads_the_end", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Running, "", 0));
    rig.client.cancel();
    REQUIRE(rig.fakeExchange.count(chat::kCancelKind) == 1);
    rig.fakeExchange.ok(chat::kCancelKind);
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Cancelled, "partly", 1));
    CHECK_FALSE(rig.client.running());
}

TEST_CASE("end_calls_done_and_forgets", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    bool done = false;
    rig.client.end([&] { done = true; });
    REQUIRE(rig.fakeExchange.count(chat::kEndKind) == 1);
    CHECK(rig.fakeExchange.sent.back().request.session.token == "t");
    CHECK_FALSE(done);
    rig.fakeExchange.ok(chat::kEndKind);
    CHECK(done);
    CHECK_FALSE(rig.client.running());
    CHECK(rig.client.entries().empty());
}

TEST_CASE("end_calls_done_when_the_exchange_fails", "[chat][client]") {
    Rig rig;
    bool done = false;
    rig.client.end([&] { done = true; });
    rig.fakeExchange.answer(chat::kEndKind, std::unexpected(std::string{"the connection is closed"}));
    CHECK(done);
}

TEST_CASE("a_reconnect_ends_a_running_turn_and_keeps_the_entries", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 1, .kind = "text", .text = "partial"}));
    rig.client.reconnected();
    CHECK_FALSE(rig.client.running());
    Shown const shown = rig.shown();
    REQUIRE(shown.size() == 3);
    CHECK(shown.at(1) == "assistant:partial");
    CHECK(shown.at(2).starts_with("error:"));
    CHECK(rig.fakeExchange.sent.back().request.kind == chat::kStateKind);
    // The new connection can send again.
    rig.client.send(turnOn("s", "1", "once more"));
    CHECK(rig.client.running());
}

TEST_CASE("a_reply_after_destruction_reaches_nothing", "[chat][client]") {
    FakeExchange exchange;
    int changes = 0;
    {
        chat::ChatClient client{exchange.exchange(), [] { return morph::session::Context{}; }, [&] { ++changes; }};
        client.send(turnOn("s", "1", "hello"));
        changes = 0;
    }
    exchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 7}));
    CHECK(changes == 0);
}

// Mutation: call `done` without asking whether there is one.
TEST_CASE("end_needs_no_callback", "[chat][client]") {
    Rig rig;
    rig.client.end(nullptr);
    rig.fakeExchange.ok(chat::kEndKind);
    CHECK_FALSE(rig.client.running());
}

// Mutation: redraw on every select.
TEST_CASE("selecting_the_same_conversation_changes_nothing", "[chat][client]") {
    Rig rig;
    rig.client.selectConversation("s", "1");
    int const changes = rig.changes;
    rig.client.selectConversation("s", "1");
    CHECK(rig.changes == changes);
}

// Mutation: read a turn's fields with no turn.
TEST_CASE("an_event_with_no_turn_is_ignored", "[chat][client]") {
    Rig rig;
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 1, .kind = "text", .text = "stray"}));
    CHECK(rig.client.entries().empty());
    CHECK(rig.fakeExchange.sent.empty());
}

// Mutation: report a lost connection when no turn was running.
TEST_CASE("a_reconnect_with_no_turn_only_probes", "[chat][client]") {
    Rig rig;
    rig.client.reconnected();
    CHECK(rig.client.entries().empty());
    REQUIRE(rig.fakeExchange.sent.size() == 1);
    CHECK(rig.fakeExchange.sent.back().request.kind == chat::kStateKind);
}

// Mutation: call the session or change callback without asking whether there is one.
TEST_CASE("a_client_works_without_a_session_or_a_change_callback", "[chat][client]") {
    FakeExchange exchange;
    chat::ChatClient client{exchange.exchange(), nullptr, nullptr};
    client.send(turnOn("s", "1", "hello"));
    CHECK(exchange.sent.back().request.session.token.empty());
    exchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 7}));
    exchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "done"));
    CHECK_FALSE(client.running());
    CHECK(client.entries().size() == 2);
}

// Mutation: take the acceptance whether or not the turn is still wanted.
TEST_CASE("an_acceptance_after_the_chat_ended_starts_nothing", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    rig.client.end(nullptr);
    rig.fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 7}));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.fakeExchange.count(chat::kStateKind) == 0);
    CHECK(rig.client.entries().empty());
}

// A turn's start can still be unanswered when the client lets the turn go on `end`, and the person then starts the
// next one. Whatever answers the earlier start, failure or acceptance, belongs to that turn.
TEST_CASE("a_late_answer_to_an_earlier_turns_start_leaves_the_next_turn_alone", "[chat][client]") {
    bool const lateFailure = GENERATE(true, false);
    CAPTURE(lateFailure);
    Rig rig;
    rig.client.send(turnOn("s", "1", "first"));
    rig.client.end(nullptr);
    rig.client.send(turnOn("s", "1", "second"));
    REQUIRE(rig.client.running());
    auto const statesBefore = rig.fakeExchange.count(chat::kStateKind);

    if (lateFailure) {
        rig.fakeExchange.answer(chat::kTurnKind, std::unexpected(std::string{"the connection was lost"}));
    } else {
        rig.fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 5}));
    }
    CHECK(rig.client.running());
    CHECK(rig.fakeExchange.count(chat::kStateKind) == statesBefore);
    CHECK(rig.shown().back() == "user:second");

    rig.fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 8}));
    CHECK(rig.client.running());
    REQUIRE(rig.fakeExchange.count(chat::kStateKind) == statesBefore + 1);
    auto const read = chat::readStateRequest(rig.fakeExchange.sent.back().request.body);
    REQUIRE(read.has_value());
    CHECK(read->turnId == 8);
}

// Mutation: read the reply's message when there is no reply.
TEST_CASE("a_turn_that_could_not_be_delivered_says_why", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    rig.fakeExchange.answer(chat::kTurnKind, std::unexpected(std::string{"not delivered"}));
    CHECK(rig.shown() == Shown{"user:hello", "error:not delivered"});
    CHECK_FALSE(rig.client.running());
}

// Mutation: keep running on an acceptance that cannot be read.
TEST_CASE("an_unreadable_acceptance_ends_the_turn", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    rig.fakeExchange.ok(chat::kTurnKind, "[1]");
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown().size() == 2);
    CHECK(rig.shown().back().starts_with("error:"));
}

// Mutation: read the state of a turn with no id.
TEST_CASE("a_resync_reads_nothing_until_a_turn_has_an_id", "[chat][client]") {
    Rig rig;
    auto const resync = [&] {
        rig.client.deliverEvent({.topic = std::string{wire::kResyncTopic}, .payload = glz::raw_json{"{}"}});
    };
    resync();
    CHECK(rig.fakeExchange.count(chat::kStateKind) == 0);
    rig.client.send(turnOn("s", "1", "hello"));
    resync();
    CHECK(rig.fakeExchange.count(chat::kStateKind) == 0);
}

// Mutation: treat a failed or unreadable state read as the turn's end.
TEST_CASE("a_state_read_that_fails_leaves_the_turn_running", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.fakeExchange.answer(chat::kStateKind, wire::makeErr("refused", 0));
    CHECK(rig.client.running());
    rig.client.deliverEvent({.topic = std::string{wire::kResyncTopic}, .payload = glz::raw_json{"{}"}});
    rig.fakeExchange.answer(chat::kStateKind, std::unexpected(std::string{"not delivered"}));
    CHECK(rig.client.running());
    rig.client.deliverEvent({.topic = std::string{wire::kResyncTopic}, .payload = glz::raw_json{"{}"}});
    rig.fakeExchange.ok(chat::kStateKind, "[1]");
    CHECK(rig.client.running());
    CHECK(rig.shown() == Shown{"user:hello"});
}

// Mutation: apply a state read to whichever turn is running now.
TEST_CASE("a_state_read_for_a_turn_that_is_over_changes_nothing", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.reconnected();
    Shown const shown = rig.shown();
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "too late"));
    CHECK(rig.shown() == shown);
}

// Mutation: leave the state's tool steps out of what is shown.
TEST_CASE("the_state_shows_a_turns_tool_steps", "[chat][client]") {
    Rig rig;
    rig.started();
    chat::TurnState state;
    state.turnId = 7;
    state.status = chat::TurnStatus::Done;
    state.text = "added";
    state.steps.push_back({.name = "lab__Add", .ok = true, .message = "{}"});
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(state));
    CHECK(rig.shown() == Shown{"user:hello", "tool:lab__Add", "assistant:added"});
}

namespace {

struct DraftRig : Rig {
    std::vector<chat::ChatClient::DraftProposal> proposals;
    DraftRig() {
        client.onDraft([this](chat::ChatClient::DraftProposal const& proposal) { proposals.push_back(proposal); });
    }
    void started(std::uint64_t origin) {
        client.send(turnOn("s", "1", "hello"), origin);
        fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 7}));
    }
};

chat::TurnEvent draftEvent(std::uint64_t seq, std::string document) {
    chat::TurnEvent event;
    event.turnId = 7;
    event.seq = seq;
    event.kind = "draft";
    event.text = std::move(document);
    return event;
}

}  // namespace

// Mutation: hand a draft on as its event comes (the rest of the turn calls instances the client has released), or for
// the event and the state both (the same document arrives twice).
TEST_CASE("a_draft_event_and_the_state_that_carries_it_hand_the_draft_on_once_with_the_turns_origin",
          "[chat][client][draft]") {
    DraftRig rig;
    rig.started(42);
    rig.client.deliverEvent(eventOf(draftEvent(1, R"({"id":"s"})")));
    // Not while the turn runs: mounting the draft replaces the instances its tools call.
    CHECK(rig.proposals.empty());

    chat::TurnState state;
    state.turnId = 7;
    state.status = chat::TurnStatus::Done;
    state.draft = R"({"id":"s"})";
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(state));
    REQUIRE(rig.proposals.size() == 1);
    CHECK(rig.proposals[0].document == R"({"id":"s"})");
    CHECK(rig.proposals[0].origin == 42);
    CHECK(rig.proposals[0].screenId == "s");
    CHECK(rig.proposals[0].identity == "1");
}

// Mutation: ignore TurnState::draft (a lost event leaves the person without the draft).
TEST_CASE("a_draft_only_the_state_carries_is_handed_on_when_the_event_was_lost", "[chat][client][draft]") {
    DraftRig rig;
    rig.started(5);
    chat::TurnState state;
    state.turnId = 7;
    state.status = chat::TurnStatus::Done;
    state.text = "done";
    state.draft = R"({"id":"s"})";
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(state));
    REQUIRE(rig.proposals.size() == 1);
    CHECK(rig.proposals[0].origin == 5);
    CHECK_FALSE(rig.client.running());
}

// Mutation: keep the first document of a turn (a later proposal never arrives).
TEST_CASE("the_last_proposal_of_a_turn_is_the_one_handed_on", "[chat][client][draft]") {
    DraftRig rig;
    rig.started(1);
    rig.client.deliverEvent(eventOf(draftEvent(1, R"({"id":"s","n":1})")));
    rig.client.deliverEvent(eventOf(draftEvent(2, R"({"id":"s","n":2})")));
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "done", 2));
    REQUIRE(rig.proposals.size() == 1);
    CHECK(rig.proposals[0].document == R"({"id":"s","n":2})");
}

// Mutation: hand on a draft event of a turn that is not the running one.
TEST_CASE("a_draft_event_of_another_turn_or_an_old_sequence_is_not_handed_on", "[chat][client][draft]") {
    DraftRig rig;
    rig.started(1);
    chat::TurnEvent other = draftEvent(1, R"({"id":"s"})");
    other.turnId = 99;
    rig.client.deliverEvent(eventOf(other));
    rig.client.deliverEvent(eventOf(draftEvent(1, R"({"id":"s","n":1})")));
    rig.client.deliverEvent(eventOf(draftEvent(1, R"({"id":"s","n":2})")));
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "done", 1));
    REQUIRE(rig.proposals.size() == 1);
    CHECK(rig.proposals[0].document == R"({"id":"s","n":1})");
}

// Mutation: send ignores the origin (a draft arrives with 0).
TEST_CASE("the_panel_binding_sends_the_origin_and_the_draft_with_the_message", "[chat][client][draft]") {
    DraftRig rig;
    ui::HostVocabulary host;
    chat::ChatPanelBinding const binding{
        host, rig.client, [] { return std::optional<chat::TurnRequest>{turnOn("s", "1", "")}; },
        [] { return std::uint64_t{77}; }, [] { return std::optional<std::string>{R"({"id":"s"})"}; }};
    ui::ValueRecord args;
    args.emplace("text", ui::Value{std::string{"change it"}});
    REQUIRE(host.run("chat.send", ui::Value{args}).kind == ui::HostCommandResult::Kind::Ran);
    REQUIRE(rig.fakeExchange.count(chat::kTurnKind) == 1);
    auto const sent = chat::readTurnRequest(rig.fakeExchange.sent.back().request.body);
    REQUIRE(sent.has_value());
    CHECK(sent->draft == std::optional<std::string>{R"({"id":"s"})"});
    rig.fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 7}));
    rig.client.deliverEvent(eventOf(draftEvent(1, R"({"id":"s"})")));
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "done", 1));
    REQUIRE(rig.proposals.size() == 1);
    CHECK(rig.proposals[0].origin == 77);
}

namespace {

using Outcome = std::optional<std::expected<std::string, std::string>>;

wire::EventBody transcriptionEvent(std::uint64_t id) {
    chat::TranscriptionEvent const event{
        .kind = std::string{chat::kTranscriptionEventKind},
        .state = {.id = id, .status = chat::TranscriptionStatus::Done, .text = std::nullopt, .error = std::nullopt}};
    return {.topic = std::string{chat::kChatTopic}, .payload = glz::raw_json{chat::writeMessage(event)}};
}

std::string transcriptionOf(std::uint64_t id, chat::TranscriptionStatus status, std::optional<std::string> text,
                            std::optional<std::string> error = std::nullopt) {
    return chat::writeMessage(
        chat::TranscriptionState{.id = id, .status = status, .text = std::move(text), .error = std::move(error)});
}

}  // namespace

// Mutation: keep reading only whether the probe's answer is ok.
TEST_CASE("chat_client_dictation_offer_comes_from_the_probe", "[chat][client][dictation]") {
    Rig rig;
    CHECK_FALSE(rig.client.dictation().has_value());
    rig.client.probe();
    chat::TurnState offered;
    offered.dictation = chat::DictationOffer{.maxSeconds = 60, .maxBytes = 1000};
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(offered));
    REQUIRE(rig.client.dictation().has_value());
    CHECK(rig.client.dictation()->maxSeconds == std::chrono::seconds{60});
    CHECK(rig.client.dictation()->maxBytes == 1000);
    rig.client.probe();
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(chat::TurnState{}));
    CHECK_FALSE(rig.client.dictation().has_value());
}

// Mutation: send the clip as raw bytes, or answer on the accept rather than on the state.
TEST_CASE("chat_client_dictation_transcribes_through_the_state", "[chat][client][dictation]") {
    Rig rig;
    Outcome outcome;
    int calls = 0;
    rig.client.transcribe(std::string{"RIFF\x00\x01", 6}, std::string{"de"},
                          [&](std::expected<std::string, std::string> text) {
                              ++calls;
                              outcome = std::move(text);
                          });
    auto const& sent = rig.fakeExchange.sent.back().request;
    REQUIRE(sent.kind == chat::kTranscribeKind);
    auto const request = chat::readTranscribeRequest(sent.body);
    REQUIRE(request.has_value());
    CHECK(ui::detail::base64Decode(request->audio) == std::string{"RIFF\x00\x01", 6});
    CHECK(request->mediaType == "audio/wav");
    CHECK(request->language == "de");

    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 5}));
    REQUIRE(rig.fakeExchange.sent.back().request.kind == chat::kTranscriptionKind);
    CHECK(chat::readTranscriptionQuery(rig.fakeExchange.sent.back().request.body)->id == 5);
    rig.fakeExchange.ok(chat::kTranscriptionKind,
                        transcriptionOf(5, chat::TranscriptionStatus::Running, std::nullopt));
    CHECK(calls == 0);

    rig.client.deliverEvent(transcriptionEvent(99));
    CHECK(rig.fakeExchange.count(chat::kTranscriptionKind) == 1);
    rig.client.deliverEvent(transcriptionEvent(5));
    CHECK(rig.fakeExchange.count(chat::kTranscriptionKind) == 2);
    rig.fakeExchange.ok(chat::kTranscriptionKind, transcriptionOf(5, chat::TranscriptionStatus::Done, "words"));
    CHECK(calls == 1);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == std::expected<std::string, std::string>{"words"});
}

// Mutation: drop a refusal or a failed state on the floor.
TEST_CASE("chat_client_dictation_reports_a_refused_or_failed_transcription", "[chat][client][dictation]") {
    Rig rig;
    Outcome refused;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { refused = text; });
    rig.fakeExchange.answer(chat::kTranscribeKind, wire::makeErr("busy: a dictation is already being transcribed", 0));
    REQUIRE(refused.has_value());
    CHECK(refused->error().starts_with("busy"));

    Outcome failed;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { failed = text; });
    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 6}));
    rig.fakeExchange.ok(chat::kTranscriptionKind, transcriptionOf(6, chat::TranscriptionStatus::Failed, std::nullopt,
                                                                  "the transcription did not answer in time"));
    REQUIRE(failed.has_value());
    CHECK(failed->error() == "the transcription did not answer in time");
}

// Mutation: leave a waiting transcription waiting across a reconnect or an end.
TEST_CASE("chat_client_dictation_answers_a_waiting_transcription_on_reconnect_and_end", "[chat][client][dictation]") {
    Rig rig;
    rig.client.probe();
    chat::TurnState offered;
    offered.dictation = chat::DictationOffer{.maxSeconds = 60, .maxBytes = 1000};
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(offered));

    Outcome lost;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { lost = text; });
    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 4}));
    rig.client.reconnected();
    REQUIRE(lost.has_value());
    CHECK(lost->error().contains("connection was lost"));

    Outcome ended;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { ended = text; });
    rig.client.end({});
    REQUIRE(ended.has_value());
    CHECK_FALSE(ended->has_value());
    CHECK_FALSE(rig.client.dictation().has_value());
}

// Mutation: read nothing on resync while a transcription waits.
TEST_CASE("chat_client_dictation_reads_a_waiting_transcription_on_resync", "[chat][client][dictation]") {
    Rig rig;
    rig.client.transcribe("clip", std::nullopt, [](std::expected<std::string, std::string> /*text*/) {});
    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 8}));
    std::size_t const before = rig.fakeExchange.count(chat::kTranscriptionKind);
    rig.client.deliverEvent({.topic = std::string{wire::kResyncTopic}, .payload = glz::raw_json{"{}"}});
    CHECK(rig.fakeExchange.count(chat::kTranscriptionKind) == before + 1);
}

// Mutation: start a second transcription while one waits.
TEST_CASE("chat_client_dictation_refuses_a_second_transcription_while_one_waits", "[chat][client][dictation]") {
    Rig rig;
    rig.client.transcribe("clip", std::nullopt, [](std::expected<std::string, std::string> /*text*/) {});
    Outcome second;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { second = text; });
    REQUIRE(second.has_value());
    CHECK_FALSE(second->has_value());
    CHECK(rig.fakeExchange.count(chat::kTranscribeKind) == 1);
}

// Mutation: let a turn's redraw cut the note off with the turn's old entries.
TEST_CASE("chat_client_dictation_note_survives_a_turn_redraw", "[chat][client][dictation]") {
    Rig rig;
    rig.started();
    rig.client.note("the microphone permission was denied");
    CHECK(rig.shown() == Shown{"user:hello", "note:the microphone permission was denied"});
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "hi there"));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:hi there", "note:the microphone permission was denied"});
    CHECK(rig.fakeExchange.count(chat::kTurnKind) == 1);
}

// Mutation: clear the conversations before answering the waiting transcription, so its note survives the end.
TEST_CASE("chat_client_dictation_end_leaves_no_note_a_waiting_answer_added", "[chat][client][dictation]") {
    Rig rig;
    rig.client.note("kept until the end");
    rig.client.transcribe("clip", std::nullopt, [&rig](std::expected<std::string, std::string> text) {
        REQUIRE_FALSE(text.has_value());
        rig.client.note(text.error());
    });
    CHECK(rig.shown() == Shown{"note:kept until the end"});
    rig.client.end({});
    CHECK(rig.shown().empty());
}

// Mutation: drop the sequence check, so an accept of an ended transcription starts reading the next one's state.
TEST_CASE("chat_client_dictation_ignores_a_stale_accept", "[chat][client][dictation]") {
    Rig rig;
    Outcome first;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { first = text; });
    rig.client.end({});
    REQUIRE(first.has_value());
    Outcome second;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { second = text; });
    // The first clip's accept arrives late, after the second transcription began.
    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 3}));
    CHECK(rig.fakeExchange.count(chat::kTranscriptionKind) == 0);
    CHECK_FALSE(second.has_value());
    // Beside it: the second's own accept is read.
    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 4}));
    CHECK(rig.fakeExchange.count(chat::kTranscriptionKind) == 1);
}

// Mutation: leave the call waiting when the state read fails or answers nonsense.
TEST_CASE("chat_client_dictation_a_failed_state_read_ends_the_call_with_its_reason", "[chat][client][dictation]") {
    Rig rig;
    Outcome lost;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { lost = text; });
    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 2}));
    rig.fakeExchange.answer(chat::kTranscriptionKind, std::unexpected(std::string{"not delivered"}));
    REQUIRE(lost.has_value());
    CHECK(lost->error() == "not delivered");

    Outcome garbled;
    rig.client.transcribe("clip", std::nullopt, [&](std::expected<std::string, std::string> text) { garbled = text; });
    rig.fakeExchange.ok(chat::kTranscribeKind, chat::writeMessage(chat::TranscribeAccepted{.id = 3}));
    rig.fakeExchange.ok(chat::kTranscriptionKind, "not json");
    REQUIRE(garbled.has_value());
    CHECK_FALSE(garbled->has_value());
}

// Mutation: ignore a failed state read in ChatClient::stateRead (the ended turn runs on, and no read follows).
TEST_CASE("an_ended_turn_whose_state_read_fails_reads_again_and_then_ends_with_the_reason", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Running, "partial", 1));
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 2, .kind = "done", .text = ""}));
    std::size_t const before = rig.fakeExchange.count(chat::kStateKind);
    // One failure reads again, and a good answer then ends the turn as usual.
    rig.fakeExchange.answer(chat::kStateKind, wire::makeErr("rate limited"));
    REQUIRE(rig.fakeExchange.count(chat::kStateKind) == before + 1);
    CHECK(rig.client.running());
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Done, "the whole reply", 2));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown() == Shown{"user:hello", "assistant:the whole reply"});

    // Every read failing: the turn ends after the third, with the reason, and a new message can be sent.
    Rig failing;
    failing.started();
    failing.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Running, "partial", 1));
    failing.client.deliverEvent(eventOf({.turnId = 7, .seq = 2, .kind = "done", .text = ""}));
    failing.fakeExchange.answer(chat::kStateKind, wire::makeErr("rate limited"));
    failing.fakeExchange.answer(chat::kStateKind, wire::makeErr("rate limited"));
    CHECK(failing.client.running());
    failing.fakeExchange.answer(chat::kStateKind, std::unexpected(std::string{"the connection dropped"}));
    CHECK_FALSE(failing.client.running());
    CHECK(failing.shown() == Shown{"user:hello", "assistant:partial",
                                   "error:the end of this turn could not be read: the connection dropped"});

    // Before the end is announced, a turn outlives the same failures and its next event reads it again.
    Rig early;
    early.started();
    for (int attempt = 0; attempt < 3; ++attempt) {
        early.fakeExchange.answer(chat::kStateKind, wire::makeErr("rate limited"));
    }
    CHECK(early.client.running());
    CHECK(early.fakeExchange.count(chat::kStateKind) == 3);
}

// Mutation: end the turn on a reconnect whatever its start came to (the server runs a message sent while the
// connection was down, and nobody sees the answer).
TEST_CASE("a_turn_sent_while_the_connection_was_down_goes_on_after_the_reconnect", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    rig.client.reconnected();
    REQUIRE(rig.client.running());
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(chat::TurnState{}));  // the probe
    rig.fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 9}));
    rig.fakeExchange.ok(chat::kStateKind, stateOf(9, chat::TurnStatus::Done, "hi", 1));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown() == Shown{"user:hello", "assistant:hi"});
}

// Mutation: end a turn on every `reconnected` (an accepted hello that was only retried ends a turn that still runs).
TEST_CASE("a_reconnect_notice_for_the_same_connection_keeps_the_turn", "[chat][client]") {
    Rig rig;
    std::uint64_t connection = 3;
    rig.client.onConnection([&] { return connection; });
    rig.started();
    rig.client.reconnected();
    CHECK(rig.client.running());
    connection = 4;
    rig.client.reconnected();
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown().back() == "error:the connection was lost, so this turn stopped");
}

// Mutation: clear what the person typed on a refusal, or accept a reply that names no turn.
TEST_CASE("a_refused_message_is_given_back_to_the_person", "[chat][client]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    rig.fakeExchange.answer(chat::kTurnKind, wire::makeErr("rate limited"));
    CHECK(rig.client.lastRefused().text == "hello");
    auto const first = rig.client.lastRefused().seq;

    rig.client.send(turnOn("s", "1", "again"));
    rig.fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 0}));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.client.lastRefused().text == "again");
    CHECK(rig.client.lastRefused().seq == first + 1);
}

// Mutation: apply the state as it answers, without the events that came while it was on its way (their text is gone
// until the turn ends).
TEST_CASE("a_state_overtaken_by_a_text_event_keeps_the_events_text", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 2, .kind = "text", .text = " there"}));
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Running, "hello", 1));
    CHECK(rig.shown() == Shown{"user:hello", "assistant:hello there"});
}

// Mutation: keep waiting when the server holds the turn no more (it runs for ever, with its text wiped).
TEST_CASE("a_turn_the_server_no_longer_holds_ends_and_keeps_its_text", "[chat][client]") {
    Rig rig;
    rig.started();
    rig.fakeExchange.ok(chat::kStateKind, stateOf(7, chat::TurnStatus::Running, "partial", 1));
    rig.client.deliverEvent(eventOf({.turnId = 7, .seq = 2, .kind = "done", .text = ""}));
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(chat::TurnState{}));
    CHECK_FALSE(rig.client.running());
    CHECK(rig.shown() == Shown{"user:hello", "assistant:partial",
                               "error:the server no longer holds this turn, so its end is not known"});
}

// Mutation: hand the transport's own words on.
TEST_CASE("an_undelivered_message_is_told_in_the_apps_words", "[chat][client]") {
    FakeExchange fake;
    chat::ChatClient client{fake.exchange(), {}, {}};
    client.onUndelivered([] { return std::string{"Not sent. Try again."}; });
    client.send(turnOn("s", "1", "hello"));
    fake.answer(chat::kTurnKind, std::unexpected(std::string{"morph: write failed: errno 32"}));
    CHECK(client.entries().back().text == "Not sent. Try again.");
}

// Mutation: measure a draft against the default limit.
TEST_CASE("the_probe_takes_the_servers_draft_limit", "[chat][client]") {
    Rig rig;
    rig.client.probe();
    chat::TurnState offered;
    offered.maxDraftBytes = 100;
    rig.fakeExchange.ok(chat::kStateKind, chat::writeMessage(offered));
    CHECK(rig.client.maxDraftBytes() == 100);
}

// Mutations: read a `models` event as the turn's end; answer with another record's instances; say nothing for a closed
// tab (the server's call then waits for its limit).
TEST_CASE("a_models_event_is_answered_with_what_the_turns_tab_holds_now", "[chat][client][models]") {
    Rig rig;
    std::optional<chat::TurnRequest> tab = turnOn("s", "1", "");
    tab->models.push_back(
        {.path = "/models/m", .alias = "m", .modelType = "T", .instanceId = 9, .primary = std::string{}});
    std::uint64_t asked = 0;
    rig.client.onModels([&](std::uint64_t origin) {
        asked = origin;
        return tab;
    });
    rig.client.send(turnOn("s", "1", "hello"), 42);
    auto const request = chat::readTurnRequest(rig.fakeExchange.sent.back().request.body);
    REQUIRE(request.has_value());
    CHECK(request->answersModels == true);
    rig.fakeExchange.ok(chat::kTurnKind, chat::writeMessage(chat::TurnAccepted{.turnId = 7}));
    auto const answer = [&](std::uint64_t seq) {
        chat::TurnEvent event;
        event.turnId = 7;
        event.seq = seq;
        event.kind = std::string{chat::kModelsEventKind};
        rig.client.deliverEvent(eventOf(event));
        REQUIRE(rig.fakeExchange.sent.back().request.kind == chat::kModelsKind);
        auto const told = chat::readTurnModels(rig.fakeExchange.sent.back().request.body);
        REQUIRE(told.has_value());
        CHECK(told->turnId == 7);
        rig.fakeExchange.ok(chat::kModelsKind);
        return told->models;
    };
    auto const held = answer(1);
    CHECK(asked == 42);
    REQUIRE(held.size() == 1);
    CHECK(held.at(0).instanceId == 9);
    tab->identity = "2";
    CHECK(answer(2).empty());
    tab.reset();
    CHECK(answer(3).empty());
    CHECK(rig.client.running());
}

// Mutation: say so whatever the client can do (the server then waits for an answer that never comes).
TEST_CASE("a_client_that_cannot_tell_its_models_does_not_offer_to", "[chat][client][models]") {
    Rig rig;
    rig.client.send(turnOn("s", "1", "hello"));
    auto const request = chat::readTurnRequest(rig.fakeExchange.sent.back().request.body);
    REQUIRE(request.has_value());
    CHECK_FALSE(request->answersModels.has_value());
}
