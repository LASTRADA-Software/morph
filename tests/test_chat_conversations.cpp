// SPDX-License-Identifier: Apache-2.0
//
// One conversation per person, screen and record, kept for a configured time and bounded in size.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <morph/ui/chat/conversations.hpp>
#include <morph/ui/chat/provider.hpp>
#include <morph/ui/chat/service.hpp>
#include <string>
#include <vector>

namespace chat = morph::ui::chat;

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

chat::Message said(std::string text) {
    return {.role = "user", .text = std::move(text), .calls = {}, .results = {}, .opaque = {}};
}
chat::Message replied(std::string text) {
    return {.role = "assistant", .text = std::move(text), .calls = {}, .results = {}, .opaque = "signed"};
}
chat::Message calling() {
    return {.role = "assistant",
            .text = {},
            .calls = {chat::ToolCall{.id = "1", .name = "tool", .argumentsJson = "{}"}},
            .results = {},
            .opaque = {}};
}
chat::Message results() {
    return {.role = "user",
            .text = {},
            .calls = {},
            .results = {chat::ToolResult{.callId = "1", .text = "ok", .isError = false}},
            .opaque = {}};
}

chat::ChatLimits limits() { return {}; }

}  // namespace

TEST_CASE("two_records_on_one_screen_keep_separate_conversations", "[chat][conversation]") {
    chat::ConversationStore store{limits()};
    auto const now = Clock::now();
    store.append({.principal = "alice", .screenId = "s", .identity = "1"}, said("one"), now);
    store.append({.principal = "alice", .screenId = "s", .identity = "2"}, said("two"), now);
    auto const first = store.history({.principal = "alice", .screenId = "s", .identity = "1"}, now);
    REQUIRE(first.size() == 1);
    CHECK(first.front().text == "one");
    CHECK(store.history({.principal = "alice", .screenId = "s", .identity = "2"}, now).front().text == "two");
}

TEST_CASE("a_screen_with_no_record_has_one_conversation", "[chat][conversation]") {
    chat::ConversationStore store{limits()};
    auto const now = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = ""};
    store.append(key, said("one"), now);
    store.append(key, replied("two"), now);
    CHECK(store.history(key, now).size() == 2);
}

TEST_CASE("two_people_on_one_record_do_not_share", "[chat][conversation]") {
    chat::ConversationStore store{limits()};
    auto const now = Clock::now();
    store.append({.principal = "alice", .screenId = "s", .identity = "1"}, said("mine"), now);
    CHECK(store.history({.principal = "bob", .screenId = "s", .identity = "1"}, now).empty());
}

TEST_CASE("the_idle_limit_ends_a_conversation", "[chat][conversation]") {
    auto configured = limits();
    configured.idleRetention = 10min;
    chat::ConversationStore store{configured};
    auto const start = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = "1"};
    store.append(key, said("one"), start);
    // Reading it counts as using it, so it stays for another ten minutes.
    CHECK(store.history(key, start + 9min).size() == 1);
    CHECK(store.history(key, start + 18min).size() == 1);
    CHECK(store.history(key, start + 29min).empty());
}

TEST_CASE("an_append_drops_every_expired_conversation", "[chat][conversation]") {
    auto configured = limits();
    configured.idleRetention = 10min;
    chat::ConversationStore store{configured};
    auto const start = Clock::now();
    store.append({.principal = "alice", .screenId = "s", .identity = "1"}, said("one"), start);
    store.append({.principal = "bob", .screenId = "s", .identity = "2"}, said("two"), start + 11min);
    CHECK(store.size() == 1);
}

TEST_CASE("endAll_ends_only_that_principals_conversations", "[chat][conversation]") {
    chat::ConversationStore store{limits()};
    auto const now = Clock::now();
    store.append({.principal = "alice", .screenId = "s", .identity = "1"}, said("a"), now);
    store.append({.principal = "alice", .screenId = "t", .identity = "1"}, said("a"), now);
    store.append({.principal = "bob", .screenId = "s", .identity = "1"}, said("b"), now);
    store.endAll("alice");
    CHECK(store.history({.principal = "alice", .screenId = "s", .identity = "1"}, now).empty());
    CHECK(store.history({.principal = "alice", .screenId = "t", .identity = "1"}, now).empty());
    CHECK(store.history({.principal = "bob", .screenId = "s", .identity = "1"}, now).size() == 1);
}

TEST_CASE("trimming_never_leaves_an_orphan_result", "[chat][conversation]") {
    auto configured = limits();
    configured.maxMessagesPerConversation = 4;
    chat::ConversationStore store{configured};
    auto const now = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = "1"};
    store.append(key, said("one"), now);
    store.append(key, calling(), now);
    store.append(key, results(), now);
    store.append(key, replied("two"), now);
    store.append(key, said("three"), now);
    auto const history = store.history(key, now);
    // Dropping only the oldest message would start the history at the call, whose result a provider cannot place.
    REQUIRE(history.size() == 1);
    CHECK(history.front().role == "user");
    CHECK(history.front().results.empty());
    CHECK(history.front().text == "three");
}

TEST_CASE("the_per_principal_conversation_cap_evicts_the_oldest", "[chat][conversation]") {
    auto configured = limits();
    configured.maxConversationsPerPrincipal = 2;
    chat::ConversationStore store{configured};
    auto const now = Clock::now();
    store.append({.principal = "alice", .screenId = "s", .identity = "1"}, said("one"), now);
    store.append({.principal = "alice", .screenId = "s", .identity = "2"}, said("two"), now + 1min);
    // Reading the first makes the second the least recently used.
    static_cast<void>(store.history({.principal = "alice", .screenId = "s", .identity = "1"}, now + 2min));
    store.append({.principal = "alice", .screenId = "s", .identity = "3"}, said("three"), now + 3min);
    store.append({.principal = "bob", .screenId = "s", .identity = "4"}, said("other"), now + 3min);
    CHECK(store.history({.principal = "alice", .screenId = "s", .identity = "2"}, now + 4min).empty());
    CHECK(store.history({.principal = "alice", .screenId = "s", .identity = "1"}, now + 4min).size() == 1);
    CHECK(store.history({.principal = "alice", .screenId = "s", .identity = "3"}, now + 4min).size() == 1);
    CHECK(store.history({.principal = "bob", .screenId = "s", .identity = "4"}, now + 4min).size() == 1);
}

// Mutation: keep a provider's opaque parts through a trim.
TEST_CASE("trimming_clears_what_only_the_untouched_conversation_could_replay", "[chat][conversation]") {
    auto configured = limits();
    configured.maxMessagesPerConversation = 3;
    chat::ConversationStore store{configured};
    auto const now = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = "1"};
    store.append(key, said("one"), now);
    store.append(key, replied("a"), now);
    CHECK(store.history(key, now).back().opaque == "signed");
    store.append(key, said("two"), now);
    store.append(key, replied("b"), now);
    auto const history = store.history(key, now);
    REQUIRE_FALSE(history.empty());
    for (chat::Message const& message : history) {
        CHECK(message.opaque.empty());
    }
}

// Mutation: bound a conversation by its message count alone.
TEST_CASE("a_conversation_is_bounded_in_bytes", "[chat][conversation]") {
    auto configured = limits();
    configured.maxConversationBytes = 100;
    chat::ConversationStore store{configured};
    auto const now = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = "1"};
    store.append(key, said(std::string(80, 'a')), now);
    store.append(key, replied("short"), now);
    store.append(key, said(std::string(80, 'b')), now);
    auto const history = store.history(key, now);
    REQUIRE_FALSE(history.empty());
    CHECK(history.front().text == std::string(80, 'b'));
    CHECK(history.size() == 1);
}

// Mutation: drop a message whose reasoning is what fills the conversation only after counting its text.
TEST_CASE("what_only_a_provider_reads_counts_towards_the_bound", "[chat][conversation]") {
    auto configured = limits();
    configured.maxConversationBytes = 100;
    chat::ConversationStore store{configured};
    auto const now = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = "1"};
    store.append(key, said("one"), now);
    auto big = replied("a");
    big.opaque = std::string(200, 'o');
    store.append(key, std::move(big), now);
    store.append(key, said("two"), now);
    auto const history = store.history(key, now);
    REQUIRE_FALSE(history.empty());
    CHECK(history.front().text == "two");
}

namespace {

// Each message's role, and whether it carries results or calls, in order.
std::string shapeOf(std::vector<chat::Message> const& history) {
    std::string out;
    for (chat::Message const& one : history) {
        out += one.role + (one.results.empty() ? "" : "+results") + (one.calls.empty() ? "" : "+calls") + " ";
    }
    return out;
}

}  // namespace

// One turn's own messages can pass the byte bound. The trim that drops what the person said must not leave the rest of
// that turn - a call, its results, the reply - opening the history, whichever of them is the one that crossed it, and
// however many are appended after the crossing.
TEST_CASE("a_turn_larger_than_the_byte_bound_never_leaves_the_history_opening_with_a_reply_or_a_result",
          "[chat][conversation]") {
    auto const now = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = "1"};
    // 60 bytes said, a 7-byte call, a 3-byte result and a 10-byte reply: 80 bytes.
    auto const turn = [&](chat::ConversationStore& store) {
        store.append(key, said(std::string(60, 'a')), now);
        store.append(key, calling(), now);
        store.append(key, results(), now);
        store.append(key, replied("done"), now);
    };
    SECTION("a turn at the bound is kept whole") {
        auto configured = limits();
        configured.maxConversationBytes = 80;
        chat::ConversationStore store{configured};
        turn(store);
        CHECK(shapeOf(store.history(key, now)) == "user assistant+calls user+results assistant ");
    }
    SECTION("a turn one byte past the bound is dropped whole") {
        auto configured = limits();
        configured.maxConversationBytes = 79;
        chat::ConversationStore store{configured};
        turn(store);
        CHECK(shapeOf(store.history(key, now)).empty());
    }
    SECTION("the round's results pass the bound") {
        auto configured = limits();
        configured.maxConversationBytes = 100;
        chat::ConversationStore store{configured};
        store.append(key, said(std::string(60, 'a')), now);
        store.append(key, calling(), now);
        auto big = results();
        big.results.front().text = std::string(60, 'r');
        store.append(key, std::move(big), now);
        store.append(key, replied("done"), now);
        CHECK(shapeOf(store.history(key, now)).empty());
    }
    SECTION("the call itself passes the bound") {
        auto configured = limits();
        configured.maxConversationBytes = 100;
        chat::ConversationStore store{configured};
        store.append(key, said(std::string(60, 'a')), now);
        auto call = calling();
        call.calls.front().argumentsJson = R"({"text":")" + std::string(40, 'x') + R"("})";
        store.append(key, std::move(call), now);
        store.append(key, results(), now);
        CHECK(shapeOf(store.history(key, now)).empty());
    }
    SECTION("the next turn starts the history again") {
        auto configured = limits();
        configured.maxConversationBytes = 79;
        chat::ConversationStore store{configured};
        turn(store);
        store.append(key, said("again"), now);
        store.append(key, replied("yes"), now);
        CHECK(shapeOf(store.history(key, now)) == "user assistant ");
    }
}

// Mutation: compare in the clock's unit in ConversationStore::history (the largest count of minutes overflows, and the
// conversation is forgotten at once).
TEST_CASE("an_idle_limit_past_the_clocks_range_never_ends_a_conversation", "[chat][conversation]") {
    auto configured = limits();
    configured.idleRetention = std::chrono::minutes::max();
    chat::ConversationStore store{configured};
    auto const start = Clock::now();
    chat::ConversationKey const key{.principal = "alice", .screenId = "s", .identity = "1"};
    store.append(key, said("one"), start);
    CHECK(store.history(key, start + 1s).size() == 1);
    CHECK(store.history(key, start + std::chrono::hours{24 * 365}).size() == 1);
    // The edge in the clock's range: exactly the limit is kept, one tick past it is not.
    configured.idleRetention = 10min;
    chat::ConversationStore bounded{configured};
    bounded.append(key, said("one"), start);
    CHECK(bounded.history(key, start + 10min).size() == 1);
    bounded.append(key, said("two"), start + 10min);
    CHECK(bounded.history(key, start + 20min + Clock::duration{1}).empty());
}

TEST_CASE("chat_limits_compare_without_overflow", "[chat][conversation]") {
    CHECK_FALSE(chat::pastLimit(Clock::duration::max(), std::chrono::minutes::max()));
    CHECK_FALSE(chat::reachedLimit(Clock::duration::max(), std::chrono::seconds::max()));
    CHECK(chat::reachedLimit(60s, std::chrono::seconds{60}));
    CHECK_FALSE(chat::pastLimit(60s, std::chrono::seconds{60}));
    CHECK(chat::pastLimit(61s, std::chrono::seconds{60}));
}
