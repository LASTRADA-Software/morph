// SPDX-License-Identifier: Apache-2.0
//
// `morph::Secret`: the handler and the wire get the value, the journal never does. Spec: docs/spec/util/secret.md.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <core/async/Task.hpp>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <future>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/redaction.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/forms/forms.hpp>
#include <morph/forms/schema_compare.hpp>
#include <morph/journal/action_log_json.hpp>
#include <morph/journal/file_action_log.hpp>
#include <morph/journal/journal.hpp>
#include <morph/ui/author.hpp>
#include <morph/util/secret.hpp>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "test_support.hpp"

using Catch::Matchers::ContainsSubstring;
using morph::Secret;

// Named rather than anonymous: a handler, an action and a result need external linkage, or the registration macros
// warn.
namespace secret_test {

struct Credentials {
    std::string user;
    Secret<std::string> password;
};

struct SignIn {
    std::string user;
    Secret<std::string> password;
    std::optional<Secret<std::string>> code;
    std::vector<Credentials> others;

    [[nodiscard]] bool validate() const { return password.reveal() != "invalid"; }
};

struct Token {
    std::string user;
    Secret<std::string> token;
};

struct Rename {
    std::string name;
};
struct Renamed {
    std::string name;
};

struct SignInLater {
    Secret<std::string> password;
};

struct Session {
    std::string signedInWith;
    std::string name;

    Token execute(SignIn const& action) {
        if (action.password.reveal() == "wrong-pw") {
            throw std::runtime_error{"wrong password"};
        }
        signedInWith = action.password.reveal();
        return Token{.user = action.user, .token = "token-value"};
    }
    Renamed execute(Rename const& action) {
        name = action.name;
        return Renamed{.name = name};
    }
};

struct AsyncSession {
    core::async::Task<Token> execute(SignInLater action) {
        if (action.password.reveal() == "wrong-pw") {
            throw std::runtime_error{"wrong password"};
        }
        co_return Token{.user = "later", .token = action.password.reveal() + "-token"};
    }
};

/// A type that holds itself, with the secret beside the recursion.
struct Node {
    std::vector<Node> children;
    std::shared_ptr<Node> parent;
    std::map<std::string, Secret<std::string>> attributes;
};
struct PlainNode {
    std::vector<PlainNode> children;
    std::string name;
};

template <typename T>
struct In {
    T value;
};
/// Twelve structs deep, each holding the next.
using Deep = In<In<In<In<In<In<In<In<In<In<In<In<Secret<int>>>>>>>>>>>>>;

/// One member, plain or secret: the two have the same schema and the same JSON.
template <typename T>
struct Login {
    T password;
    std::optional<T> code;
};

}  // namespace secret_test

BRIDGE_REGISTER_MODEL(secret_test::Session, "T_SecretSession")
BRIDGE_REGISTER_ACTION(secret_test::Session, secret_test::SignIn, "T_SecretSignIn")
BRIDGE_REGISTER_ACTION(secret_test::Session, secret_test::Rename, "T_SecretRename")
BRIDGE_REGISTER_MODEL(secret_test::AsyncSession, "T_SecretAsyncSession")
BRIDGE_REGISTER_ACTION(secret_test::AsyncSession, secret_test::SignInLater, "T_SecretSignInLater")

template <typename T>
concept Streamable = requires(std::ostream& out, T const& value) { out << value; };

// Mutations: give Secret a conversion to T, or an operator<<.
static_assert(!std::is_convertible_v<Secret<std::string>, std::string>);
static_assert(!std::is_convertible_v<Secret<std::string>, std::string_view>);
static_assert(!std::is_constructible_v<std::string, Secret<std::string>>);
static_assert(!std::is_default_constructible_v<std::formatter<Secret<std::string>, char>>);
static_assert(!Streamable<Secret<std::string>>);

// Mutations: stop the walk past a depth of 8 (Deep), or drop the optional, pointer, variant, pair, map or range
// branch.
static_assert(morph::holdsSecret<Secret<int>>());
static_assert(morph::holdsSecret<secret_test::SignIn>());
static_assert(morph::holdsSecret<secret_test::Node>());
static_assert(morph::holdsSecret<secret_test::Deep>());
static_assert(morph::holdsSecret<std::optional<Secret<int>>>());
static_assert(morph::holdsSecret<std::unique_ptr<Secret<int>>>());
static_assert(morph::holdsSecret<std::variant<int, Secret<int>>>());
static_assert(morph::holdsSecret<std::pair<int, Secret<int>>>());
static_assert(morph::holdsSecret<std::map<std::string, Secret<int>>>());
static_assert(morph::holdsSecret<std::vector<Secret<int>> const&>());
static_assert(!morph::holdsSecret<secret_test::Rename>());
static_assert(!morph::holdsSecret<secret_test::PlainNode>());

// Mutation: default ActionFacts::credential to false.
static_assert(morph::ui::author::ActionFacts<secret_test::SignIn>::credential);
static_assert(!morph::ui::author::ActionFacts<secret_test::Rename>::credential);

namespace {

using morph::journal::InMemoryActionLog;
using morph::journal::LogEntry;
using morph::journal::Outcome;
using morph::journal::SessionLog;
using secret_test::SignIn;
using secret_test::Token;

constexpr std::string_view kBody =
    R"({"user":"ann","password":"hunter2","code":"one-time-code","others":[{"user":"bob","password":"swordfish"}]})";
constexpr std::string_view kEntryPayload =
    R"({"user":"ann","password":"[secret]","code":"[secret]","others":[{"user":"bob","password":"[secret]"}]})";

SignIn signIn() {
    return SignIn{.user = "ann",
                  .password = "hunter2",
                  .code = "one-time-code",
                  .others = {{.user = "bob", .password = "swordfish"}}};
}

/// Whether the entry, as the file log writes it, holds any value this file passes as a secret.
bool leaks(LogEntry const& entry) {
    std::string const line = morph::journal::toJson(entry);
    return line.contains("hunter2") || line.contains("swordfish") || line.contains("one-time-code") ||
           line.contains("wrong-pw") || line.contains("token-value") || line.contains("later-pw");
}

/// A holder of `T_SecretSession` with @p Log attached, dispatched to by JSON as the server does.
template <typename Log>
struct Dispatched {
    std::shared_ptr<Log> log = std::make_shared<Log>(morph::testing::storageOwner());
    std::unique_ptr<morph::model::detail::IModelHolder> holder =
        morph::model::detail::defaultRegistry().create("T_SecretSession");
    Dispatched() { holder->attachActionLog(log, std::string{}); }
    std::string dispatch(std::string_view action, std::string_view body) {
        return morph::model::detail::defaultDispatcher().dispatch("T_SecretSession", action, *holder, body);
    }
    [[nodiscard]] std::vector<LogEntry> entries() const {
        morph::testing::storageOwner().drain();
        return log->entries();
    }
};

struct LocalRig {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), owner};
};

}  // namespace

// Mutations: journal payloadOf() itself, or resultJson itself, in journalSuccess; reply with the redacted result.
TEST_CASE("secret: a dispatched action's handler and reply get the values, its entry does not", "[secret][journal]") {
    Dispatched<InMemoryActionLog> run;
    CHECK(run.dispatch("T_SecretSignIn", kBody) == R"({"user":"ann","token":"token-value"})");
    CHECK(run.holder->into<secret_test::Session>().signedInWith == "hunter2");

    auto const entries = run.entries();
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].outcome == Outcome::Succeeded);
    CHECK(entries[0].payload == kEntryPayload);
    CHECK(entries[0].result == R"({"user":"ann","token":"[secret]"})");
    CHECK(entries[0].redacted);
    CHECK_FALSE(leaks(entries[0]));
}

// Mutation: in journaledPayload, return payloadOf() for an in-process payload.
TEST_CASE("secret: an action run in process leaves its secrets out of the entry too", "[secret][journal]") {
    auto const log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    {
        morph::journal::ScopedActionLog const installed{log};
        LocalRig rig;
        morph::bridge::BridgeHandler<secret_test::Session> handler{rig.bridge, &rig.owner};
        Token const token = morph::testing::awaitValueOn(rig.owner, handler.execute(signIn()));
        CHECK(token.token.reveal() == "token-value");
    }
    morph::testing::storageOwner().drain();
    auto const entries = log->entries();
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].inProcess);
    CHECK(entries[0].payload == kEntryPayload);
    CHECK(entries[0].redacted);
    CHECK_FALSE(leaks(entries[0]));
}

// Mutation: journal payloadOf() itself in journalFailure.
TEST_CASE("secret: a refused action's entry holds no secret", "[secret][journal]") {
    Dispatched<InMemoryActionLog> run;
    CHECK_THROWS(run.dispatch("T_SecretSignIn", R"({"user":"ann","password":"wrong-pw"})"));
    auto const entries = run.entries();
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].outcome == Outcome::Failed);
    CHECK(entries[0].error == "wrong password");
    CHECK(entries[0].payload == R"({"user":"ann","password":"[secret]","others":[]})");
    CHECK(entries[0].redacted);
}

// The entry is the same for a secret that is empty, missing or set. Mutation: write an empty secret as it is.
TEST_CASE("secret: an empty secret looks the same as a set one", "[secret][journal]") {
    Dispatched<InMemoryActionLog> run;
    static_cast<void>(run.dispatch("T_SecretSignIn", R"({"user":"ann","password":""})"));
    static_cast<void>(run.dispatch("T_SecretSignIn", R"({"user":"ann"})"));
    static_cast<void>(run.dispatch("T_SecretSignIn", R"({"user":"ann","password":"hunter2"})"));
    auto const entries = run.entries();
    REQUIRE(entries.size() == 3);
    CHECK(entries[0].payload == R"({"user":"ann","password":"[secret]","others":[]})");
    CHECK(entries[1].payload == entries[0].payload);
    CHECK(entries[2].payload == entries[0].payload);
}

// Mutation: blank the secrets in the received text instead of writing the decoded action.
TEST_CASE("secret: a key the action does not declare is left out of the entry", "[secret][journal]") {
    Dispatched<InMemoryActionLog> run;
    static_cast<void>(run.dispatch("T_SecretSignIn", R"({"user":"ann","pasword":"hunter2"})"));
    auto const entries = run.entries();
    REQUIRE(entries.size() == 1);
    CHECK_FALSE(leaks(entries[0]));
}

// Both outcomes of a Task handler, through the server's asynchronous dispatch.
TEST_CASE("secret: a Task handler's entries hold no secret", "[secret][journal][coroutine]") {
    auto const log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    {
        morph::journal::ScopedActionLog const installed{log};
        LocalRig rig;
        morph::bridge::BridgeHandler<secret_test::AsyncSession> handler{rig.bridge, &rig.owner};
        CHECK(
            morph::testing::awaitValueOn(rig.owner, handler.execute(secret_test::SignInLater{.password = "later-pw"}))
                .token.reveal() == "later-pw-token");
        CHECK_THROWS(morph::testing::awaitValueOn(rig.owner,
                                                  handler.execute(secret_test::SignInLater{.password = "wrong-pw"})));
    }
    morph::testing::storageOwner().drain();
    auto const entries = log->entries();
    REQUIRE(entries.size() == 2);
    for (LogEntry const& entry : entries) {
        CHECK(entry.payload == R"({"password":"[secret]"})");
        CHECK(entry.redacted);
        CHECK_FALSE(leaks(entry));
    }
    CHECK(entries[0].result == R"({"user":"later","token":"[secret]"})");
}

// Mutation: leave `redacted` out of LogEntry's record, or set it for every action.
TEST_CASE("secret: the file log keeps the mark, and an action without a secret has none", "[secret][journal][file]") {
    std::filesystem::path const path = std::filesystem::temp_directory_path() / "morph_secret_log.jsonl";
    std::filesystem::remove(path);
    {
        auto const log = std::make_shared<morph::journal::FileActionLog>(morph::testing::storageOwner(), path);
        auto const holder = morph::model::detail::defaultRegistry().create("T_SecretSession");
        holder->attachActionLog(log, std::string{});
        auto& dispatcher = morph::model::detail::defaultDispatcher();
        static_cast<void>(dispatcher.dispatch("T_SecretSession", "T_SecretSignIn", *holder, kBody));
        static_cast<void>(dispatcher.dispatch("T_SecretSession", "T_SecretRename", *holder, R"({"name":"desk"})"));
        morph::testing::storageOwner().drain();
        log->flush();
    }
    {
        morph::journal::FileActionLog const reopened{morph::testing::storageOwner(), path};
        auto const entries = reopened.entries();
        REQUIRE(entries.size() == 2);
        CHECK(entries[0].redacted);
        CHECK_FALSE(leaks(entries[0]));
        CHECK_FALSE(entries[1].redacted);
        CHECK(entries[1].payload == R"({"name":"desk"})");
    }
    std::filesystem::remove(path);
    // A line written before the mark existed.
    CHECK_FALSE(morph::journal::fromJson(R"({"modelType":"M","actionType":"A"})").redacted);
}

// Mutation: remove refuseRedactedEntry from replay() (the action runs with "[secret]" as its password); call it on
// failed entries too (the last check throws).
TEST_CASE("secret: replay refuses an entry recorded without its secret, naming the action", "[secret][journal]") {
    Dispatched<InMemoryActionLog> run;
    static_cast<void>(run.dispatch("T_SecretRename", R"({"name":"desk"})"));
    static_cast<void>(run.dispatch("T_SecretSignIn", kBody));
    CHECK_THROWS_AS(morph::journal::replay("T_SecretSession", run.entries()), morph::journal::RedactedEntryError);
    CHECK_THROWS_WITH(morph::journal::replay("T_SecretSession", run.entries()),
                      ContainsSubstring("T_SecretSession/T_SecretSignIn"));

    Dispatched<InMemoryActionLog> refused;
    static_cast<void>(refused.dispatch("T_SecretRename", R"({"name":"desk"})"));
    CHECK_THROWS(refused.dispatch("T_SecretSignIn", R"({"user":"ann","password":"wrong-pw"})"));
    auto const rebuilt = morph::journal::replay("T_SecretSession", refused.entries());
    CHECK(rebuilt->into<secret_test::Session>().name == "desk");
}

// An entry recorded while the member was a plain string: a migration returns it as it is. Mutation: refuse every entry
// of an action that holds a secret, whatever the entry says.
TEST_CASE("secret: an entry from before the member was secret replays through a migration", "[secret][journal]") {
    LogEntry old;
    old.modelType = "T_SecretSession";
    old.actionType = "T_SecretSignIn";
    old.payload = kBody;
    old.schema = "shape-of-the-plain-member";
    CHECK_THROWS_AS(morph::journal::replay("T_SecretSession", {old}), morph::journal::SchemaMismatchError);
    morph::journal::PayloadMigrationRegistry migrations;
    migrations.add(old.modelType, old.actionType, old.schema,
                   [](std::string_view payload) { return std::string{payload}; });
    auto const rebuilt = morph::journal::replay("T_SecretSession", {old}, morph::model::detail::defaultRegistry(),
                                                morph::model::detail::defaultDispatcher(), migrations);
    CHECK(rebuilt->into<secret_test::Session>().signedInWith == "hunter2");
}

// Mutation: drop undoLast's restore of the taken entry on a throw (the history shrinks).
TEST_CASE("secret: undo refuses to replay an entry recorded without its secret, and keeps the history",
          "[secret][journal]") {
    Dispatched<SessionLog> run;
    static_cast<void>(run.dispatch("T_SecretRename", R"({"name":"desk"})"));
    static_cast<void>(run.dispatch("T_SecretSignIn", kBody));
    static_cast<void>(run.dispatch("T_SecretRename", R"({"name":"shelf"})"));
    REQUIRE(run.entries().size() == 3);
    CHECK_THROWS_AS(run.log->undoLast("T_SecretSession"), morph::journal::RedactedEntryError);
    CHECK(run.entries().size() == 3);

    // Taking back the action with the secret itself runs only the entries before it.
    Dispatched<SessionLog> last;
    static_cast<void>(last.dispatch("T_SecretRename", R"({"name":"desk"})"));
    static_cast<void>(last.dispatch("T_SecretSignIn", kBody));
    auto const undone = last.log->undoLast("T_SecretSession");
    CHECK(undone->into<secret_test::Session>().name == "desk");
    CHECK(undone->into<secret_test::Session>().signedInWith.empty());
    CHECK(last.entries().size() == 1);
}

// Mutation: quote the JSON in parseError for every type.
TEST_CASE("secret: the error of a malformed request or reply does not quote it", "[secret]") {
    using Traits = morph::model::ActionTraits<SignIn>;
    auto const textOf = [](auto const& read) -> std::string {
        try {
            static_cast<void>(read());
        } catch (morph::model::detail::ParseError const& error) {
            return error.what();
        }
        return "no error";
    };
    std::string const request = textOf([] { return Traits::fromJson(R"({"password":"hunter2","user":7})"); });
    CHECK_THAT(request, ContainsSubstring(" at byte "));
    CHECK_FALSE(request.contains("hunter2"));
    std::string const reply = textOf([] { return Traits::resultFromJson(R"({"token":"hunter2","user":7})"); });
    CHECK_THAT(reply, ContainsSubstring(" at byte "));
    CHECK_FALSE(reply.contains("hunter2"));
    // An action without a secret keeps the text around the failure.
    std::string const plain =
        textOf([] { return morph::model::ActionTraits<secret_test::Rename>::fromJson(R"({"name":7})"); });
    CHECK_THAT(plain, ContainsSubstring(R"({"name":7})"));
}

// Mutations: write the placeholder without the option; give the schema another type; drop the Inner shape.
TEST_CASE("secret: a member that becomes secret keeps its JSON and its schema, and changes the fingerprint",
          "[secret][forms]") {
    using Plain = secret_test::Login<std::string>;
    using Hidden = secret_test::Login<Secret<std::string>>;
    CHECK(morph::json::write(Hidden{.password = "a\"\x01z", .code = std::nullopt}) ==
          morph::json::write(Plain{.password = "a\"\x01z", .code = std::nullopt}));
    CHECK(morph::json::write(Hidden{.password = "a", .code = "b"}) ==
          morph::json::write(Plain{.password = "a", .code = "b"}));
    for (auto const direction : {morph::forms::SchemaDirection::Input, morph::forms::SchemaDirection::Output}) {
        auto const changes = morph::forms::compareSchemas(morph::forms::schemaJson<Plain>(),
                                                          morph::forms::schemaJson<Hidden>(), direction);
        REQUIRE(changes.has_value());
        CHECK(changes->empty());
    }
    CHECK(morph::model::payloadShapeString<Hidden>() != morph::model::payloadShapeString<Plain>());
    CHECK(morph::model::payloadShapeString<Hidden>() !=
          morph::model::payloadShapeString<secret_test::Login<Secret<int>>>());
}

// Mutation: read into the value the secret holds (the list keeps its old element).
TEST_CASE("secret: reading into a secret that holds a value replaces it, and a failed read keeps it", "[secret]") {
    Secret<std::map<std::string, int>> secret{std::map<std::string, int>{{"old", 1}}};
    REQUIRE_FALSE(glz::read_json(secret, R"({"new":2})"));
    CHECK(secret.reveal() == std::map<std::string, int>{{"new", 2}});
    CHECK(static_cast<bool>(glz::read_json(secret, R"({"newer":)")));
    CHECK(secret.reveal() == std::map<std::string, int>{{"new", 2}});
}

// Mutation: drop Revealed from BodyField (the body does not compile, or the null is not coalesced).
TEST_CASE("secret: a screen fills a secret member as it fills a plain one", "[secret][ui]") {
    using morph::ui::author::Body;
    using morph::ui::author::Handle;
    using Plain = secret_test::Login<std::string>;
    using Hidden = secret_test::Login<Secret<std::string>>;
    auto const typed = Handle<std::string>::raw(morph::ui::Json{{"ref", "password"}});
    CHECK(Body<Hidden>{{&Hidden::password, typed}}.json().dump() ==
          Body<Plain>{{&Plain::password, typed}}.json().dump());
}
