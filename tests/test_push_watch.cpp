// SPDX-License-Identifier: Apache-2.0

// The server's per-connection watch table and the core `watch`/`unwatch`
// kinds: what a watch may name, how it is stored, and what drops it.

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <latch>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/connection_writer.hpp>
#include <morph/core/detail/change_coalescer.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/observability.hpp>
#include <morph/core/records.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/session/session.hpp>
#include <morph/util/json_write.hpp>
#include <mutex>
#include <optional>
#include <semaphore>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef __linux__
#include <sys/resource.h>
#endif

#include "test_support.hpp"

// Glaze reflects member names through an external-linkage object, so these types cannot sit in an
// anonymous namespace.
namespace push_watch_test {

struct Row {
    std::int64_t id{};
    std::string name;
};

struct RowList {
    std::vector<Row> rows;
};

struct ListRows {
    int limit{};
};

struct SecretRow {
    std::int64_t id{};
};

struct SecretList {
    std::vector<SecretRow> rows;
};

struct ListSecrets {
    int limit{};
};

struct RowModel {
    RowList execute(ListRows const& /*action*/) { return {}; }
};

struct SecretModel {
    SecretList execute(ListSecrets const& /*action*/) { return {}; }
};

struct FanRow {
    std::int64_t id{};
    std::string name;
};

struct FanRowList {
    std::vector<FanRow> rows;
};

struct FanOther {
    std::int64_t id{};
};

struct FanOtherList {
    std::vector<FanOther> rows;
};

/// Edits one row and returns it.
struct EditFanRow {
    std::int64_t id{};
};

/// Edits one row after `delayMs`, so an execute timeout can answer first.
struct SlowEditFanRow {
    std::int64_t id{};
    int delayMs{};
};

/// Declares it edits rows, then fails.
struct FailFanRow {
    std::int64_t id{};
};

/// Reads the other record type; only there so a connection can watch it.
struct ListFanOthers {
    int limit{};
};

/// Changes the instance's own state.
struct TouchFan {
    int by{};
};

/// Lists rows; holds the row record without changing it.
struct ListFanRows {
    int limit{};
};

/// A record whose keys must not reach other principals.
struct FanPrivate {
    std::int64_t id{};
};

struct FanPrivateList {
    std::vector<FanPrivate> rows;
};

/// Edits one private-keyed row and returns it.
struct EditFanPrivate {
    std::int64_t id{};
};

/// Changes the instance's own state once the test releases `fanGate()`, so
/// the test can act between its admission and its fan-out.
struct GatedTouchFan {
    int by{};
};

/// Reads the instance once the test releases `fanGate()`; declares no effects, so nothing is posted to the server
/// strand when it finishes.
struct GatedReadFan {
    int by{};
};

/// Released by a test to let one `GatedTouchFan` or `GatedReadFan` finish.
inline std::binary_semaphore& fanGate() {
    static std::binary_semaphore gate{0};
    return gate;
}

/// A row that expires by the clock alone.
struct TimedRow {
    std::int64_t id{};
};

struct TimedRowList {
    std::vector<TimedRow> rows;
};

/// Reports the next instant a timed row expires.
struct NextTimedExpiry {};

/// Changes which instant is next, as an action that adds a row with an earlier expiry would.
struct SetTimedExpiry {
    std::int64_t atMs{};
};

/// The instant `NextTimedExpiry` reports in epoch milliseconds; zero reports none.
inline std::atomic<std::int64_t>& timedNextMs() {
    static std::atomic<std::int64_t> value{0};
    return value;
}

/// The server's clock in these cases, in epoch milliseconds; the tests advance it without sleeping.
inline std::atomic<std::int64_t>& timedClockMs() {
    static std::atomic<std::int64_t> value{0};
    return value;
}

/// While set, `NextTimedExpiry` waits before it answers, so a test can move the clock during an ask.
inline std::atomic<bool>& timedAskHeld() {
    static std::atomic<bool> value{false};
    return value;
}

/// How many asks reached the model.
inline std::atomic<int>& timedAsks() {
    static std::atomic<int> value{0};
    return value;
}

struct TimedModel {
    std::optional<::morph::time::DateTime> execute(NextTimedExpiry const& /*action*/) {
        ++timedAsks();
        static_cast<void>(::morph::testing::waitUntil([] { return !timedAskHeld().load(); }));
        auto const next = timedNextMs().load();
        if (next == 0) {
            return std::nullopt;
        }
        return ::morph::time::DateTime{
            std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{next}}};
    }
    TimedRowList execute(SetTimedExpiry const& action) {
        timedNextMs().store(action.atMs);
        return {};
    }
};

struct FanModel {
    int touched = 0;
    FanRowList execute(EditFanRow const& action) { return {.rows = {{.id = action.id, .name = "edited"}}}; }
    FanRowList execute(SlowEditFanRow const& action) {
        std::this_thread::sleep_for(std::chrono::milliseconds{action.delayMs});
        return {.rows = {{.id = action.id, .name = "slow"}}};
    }
    FanRowList execute(FailFanRow const& /*action*/) { throw std::runtime_error("edit failed"); }
    FanOtherList execute(ListFanOthers const& /*action*/) { return {}; }
    int execute(TouchFan const& action) { return touched += action.by; }
    FanRowList execute(ListFanRows const& /*action*/) { return {}; }
    FanPrivateList execute(EditFanPrivate const& action) { return {.rows = {{.id = action.id}}}; }
    int execute(GatedTouchFan const& action) {
        (void)fanGate().try_acquire_for(std::chrono::seconds{5});
        return touched += action.by;
    }
    [[nodiscard]] int execute(GatedReadFan const& action) const {
        (void)fanGate().try_acquire_for(std::chrono::seconds{5});
        return touched + action.by;
    }
};

}  // namespace push_watch_test

using namespace push_watch_test;

BRIDGE_REGISTER_RECORD(Row, "T_WatchRow")
BRIDGE_REGISTER_RECORD(SecretRow, "T_WatchSecret")
BRIDGE_REGISTER_MODEL(RowModel, "T_WatchRowModel")
BRIDGE_REGISTER_ACTION(RowModel, ListRows, "T_WatchListRows")
BRIDGE_REGISTER_MODEL(SecretModel, "T_WatchSecretModel")
BRIDGE_REGISTER_ACTION(SecretModel, ListSecrets, "T_WatchListSecrets")

BRIDGE_REGISTER_RECORD(FanRow, "T_FanRow")
BRIDGE_REGISTER_RECORD(FanOther, "T_FanOther")
BRIDGE_REGISTER_MODEL(FanModel, "T_FanModel")
BRIDGE_REGISTER_ACTION(FanModel, EditFanRow, "T_FanEdit")
BRIDGE_REGISTER_EFFECTS(EditFanRow, morph::effects::updates<FanRow>)
BRIDGE_REGISTER_ACTION(FanModel, SlowEditFanRow, "T_FanSlowEdit")
BRIDGE_REGISTER_EFFECTS(SlowEditFanRow, morph::effects::updates<FanRow>)
BRIDGE_REGISTER_ACTION(FanModel, FailFanRow, "T_FanFail")
BRIDGE_REGISTER_EFFECTS(FailFanRow, morph::effects::updates<FanRow>)
BRIDGE_REGISTER_ACTION(FanModel, ListFanOthers, "T_FanListOthers")
BRIDGE_REGISTER_ACTION(FanModel, TouchFan, "T_FanTouch")
BRIDGE_REGISTER_EFFECTS(TouchFan, morph::effects::changesInstance)
BRIDGE_REGISTER_ACTION(FanModel, ListFanRows, "T_FanListRows")
BRIDGE_REGISTER_RECORD(FanPrivate, "T_FanPrivate", morph::record::privateKeys)
BRIDGE_REGISTER_ACTION(FanModel, EditFanPrivate, "T_FanEditPrivate")
BRIDGE_REGISTER_EFFECTS(EditFanPrivate, morph::effects::updates<FanPrivate>)
BRIDGE_REGISTER_ACTION(FanModel, GatedTouchFan, "T_FanGatedTouch")
BRIDGE_REGISTER_EFFECTS(GatedTouchFan, morph::effects::changesInstance)
BRIDGE_REGISTER_ACTION(FanModel, GatedReadFan, "T_FanGatedRead")

BRIDGE_REGISTER_RECORD(TimedRow, "T_TimedRow")
BRIDGE_REGISTER_MODEL(TimedModel, "T_TimedModel")
BRIDGE_REGISTER_ACTION(TimedModel, NextTimedExpiry, "T_TimedNext")
BRIDGE_REGISTER_CHANGES_AT(TimedModel, NextTimedExpiry, TimedRow)
BRIDGE_REGISTER_ACTION(TimedModel, SetTimedExpiry, "T_TimedSet")
BRIDGE_REGISTER_EFFECTS(SetTimedExpiry, morph::effects::changes<TimedRow>)

namespace {

using ::morph::backend::ConnectionId;
using ::morph::backend::RemoteServer;

constexpr std::string_view kSecretModel = "T_WatchSecretModel";

/// What one `authorizeInstance` call was asked.
struct InstanceQuestion {
    std::string modelType;
    std::string actionType;
    std::uint64_t modelId{};
    std::string owner;
};

/// Verifies a session by its token: the principal is the token up to a `:`,
/// so `alice` and `alice:scoped` are two tokens of one principal. Refuses every
/// action and instance of the secret model, and every action to a `:scoped`
/// token.
struct SecretGuard final : ::morph::session::IAuthorizer {
    mutable std::atomic<int> authorizeCalls{0};
    mutable std::atomic<int> authenticateCalls{0};
    mutable std::mutex mtx;
    mutable std::vector<InstanceQuestion> instanceQuestions;

    [[nodiscard]] bool authorize(const ::morph::session::Context& ctx, std::string_view modelType,
                                 std::string_view /*actionType*/) const override {
        authorizeCalls.fetch_add(1);
        return modelType != kSecretModel && !ctx.token.ends_with(":scoped");
    }
    [[nodiscard]] std::optional<std::string> authenticate(const ::morph::session::Context& ctx) const override {
        authenticateCalls.fetch_add(1);
        if (ctx.token.empty()) {
            return std::nullopt;
        }
        return ctx.token.substr(0, ctx.token.find(':'));
    }
    [[nodiscard]] bool authorizeInstance(const ::morph::session::Context& /*ctx*/, std::string_view modelType,
                                         std::string_view actionType, std::uint64_t modelId,
                                         std::string_view ownerPrincipal) const override {
        std::scoped_lock const lock{mtx};
        instanceQuestions.push_back({.modelType = std::string{modelType},
                                     .actionType = std::string{actionType},
                                     .modelId = modelId,
                                     .owner = std::string{ownerPrincipal}});
        return modelType != kSecretModel;
    }
};

/// Overrides only `authorize`, refusing the secret model's actions: its
/// `authorizeInstance` is the allow-all default.
struct AuthorizeOnly final : ::morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(const ::morph::session::Context& /*ctx*/, std::string_view modelType,
                                 std::string_view /*actionType*/) const override {
        return modelType != kSecretModel;
    }
};

struct Rig {
    ::morph::exec::ThreadPoolExecutor pool{2};
    std::shared_ptr<SecretGuard> guard = std::make_shared<SecretGuard>();
    std::shared_ptr<RemoteServer> server;

    explicit Rig(std::shared_ptr<::morph::session::IAuthorizer> authorizer = nullptr)
        : server{std::make_shared<RemoteServer>(pool, authorizer ? std::move(authorizer) : guard)} {}

    /// Sends @p kind with @p body on @p cid, signed as @p principal, and returns the reply.
    ::morph::wire::Envelope send(ConnectionId cid, std::string_view kind, ::morph::wire::WatchBody const& body,
                                 std::string const& principal = "alice") {
        ::morph::wire::Envelope env;
        env.kind = std::string{kind};
        env.callId = 7;
        env.session.token = principal;
        env.body = glz::write_json(body).value_or(std::string{});
        return ::morph::wire::decode(server->handleInline(::morph::wire::encode(env), cid));
    }

    /// Sends a `watch` and returns its decoded `ok` reply.
    ::morph::wire::WatchReply watch(ConnectionId cid, ::morph::wire::WatchBody const& body,
                                    std::string const& principal = "alice") {
        auto const reply = send(cid, ::morph::wire::kWatchKind, body, principal);
        REQUIRE(reply.kind == "ok");
        auto parsed = ::morph::wire::readWatchReply(reply.body);
        REQUIRE(parsed);
        return *parsed;
    }

    /// Runs @p read on the server strand and returns what it returned.
    template <class Fn>
    auto onStrand(Fn read) {
        std::optional<decltype(read(server->watchTable()))> answer;
        std::latch done{1};
        server->strand().post([&] {
            answer.emplace(read(server->watchTable()));
            done.count_down();
        });
        done.wait();
        return std::move(*answer);
    }

    std::vector<ConnectionId> recordWatchers(std::string_view record) {
        return onStrand([record](auto const& table) { return table.watchersOf(record); });
    }

    std::vector<ConnectionId> instanceWatchers(std::string_view modelType, std::string_view primary) {
        return onStrand([modelType, primary](auto const& table) { return table.watchersOf(modelType, primary); });
    }
};

::morph::wire::WatchBody records(std::vector<std::string> names, bool replace = false) {
    return {.records = std::move(names), .instances = {}, .replace = replace};
}

::morph::wire::WatchBody instance(std::string modelType, std::string primary) {
    return {.records = {}, .instances = {{.modelType = std::move(modelType), .primary = std::move(primary)}}};
}

}  // namespace

TEST_CASE("watch_record_admitted", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    auto const reply = rig.watch(cid, records({"T_WatchRow"}));
    CHECK(reply.refusedRecords.empty());
    CHECK(reply.refusedInstances.empty());
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});

    // The watch keeps the session it arrived with and the principal verified from it.
    auto const stored = rig.onStrand([cid](auto const& table) -> std::optional<std::pair<std::string, std::string>> {
        auto const* watch = table.watchOf(cid, "T_WatchRow");
        if (watch == nullptr) {
            return std::nullopt;
        }
        return std::pair{watch->principal, watch->context.token};
    });
    REQUIRE(stored);
    CHECK(stored->first == "alice");
    CHECK(stored->second == "alice");

    // A record no registered record has is refused, as is a record no action's result holds... and
    // `unwatch` takes the admitted one away again.
    auto const unknown = rig.watch(cid, records({"T_WatchNoSuchRecord"}));
    CHECK(unknown.refusedRecords == std::vector<std::string>{"T_WatchNoSuchRecord"});
    auto const unwatched = rig.send(cid, ::morph::wire::kUnwatchKind, records({"T_WatchRow"}));
    CHECK(unwatched.kind == "ok");
    CHECK(rig.recordWatchers("T_WatchRow").empty());
}

TEST_CASE("watch_on_unreadable_type_refused", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    ::morph::wire::WatchBody body = records({"T_WatchSecret", "T_WatchRow"});
    body.instances = {{.modelType = std::string{kSecretModel}, .primary = "k1"},
                      {.modelType = "T_WatchRowModel", .primary = "k1"}};
    auto const reply = rig.watch(cid, body);

    CHECK(reply.refusedRecords == std::vector<std::string>{"T_WatchSecret"});
    REQUIRE(reply.refusedInstances.size() == 1U);
    CHECK(reply.refusedInstances.front().modelType == kSecretModel);
    CHECK(reply.refusedInstances.front().primary == "k1");
    CHECK(rig.recordWatchers("T_WatchSecret").empty());
    CHECK(rig.instanceWatchers(kSecretModel, "k1").empty());
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
    CHECK(rig.instanceWatchers("T_WatchRowModel", "k1") == std::vector<ConnectionId>{cid});
}

TEST_CASE("instance_watch_stored_before_instance_exists", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    // No client has registered or attached `T_WatchRowModel` under "never-made": the topic is kept by
    // its key alone.
    auto const reply = rig.watch(cid, instance("T_WatchRowModel", "never-made"));
    CHECK(reply.refusedInstances.empty());
    CHECK(rig.instanceWatchers("T_WatchRowModel", "never-made") == std::vector<ConnectionId>{cid});
    CHECK(rig.instanceWatchers("T_WatchRowModel", "other").empty());
}

TEST_CASE("replace_supersedes", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    auto const other = rig.server->openConnection();

    ::morph::wire::WatchBody first = records({"T_WatchRow"});
    first.instances = {{.modelType = "T_WatchRowModel", .primary = "a"}};
    (void)rig.watch(cid, first);
    (void)rig.watch(other, records({"T_WatchRow"}));

    ::morph::wire::WatchBody full = instance("T_WatchRowModel", "b");
    full.replace = true;
    auto const reply = rig.watch(cid, full);
    CHECK(reply.refusedInstances.empty());

    // The connection's set is exactly the body; another connection's is untouched.
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{other});
    CHECK(rig.instanceWatchers("T_WatchRowModel", "a").empty());
    CHECK(rig.instanceWatchers("T_WatchRowModel", "b") == std::vector<ConnectionId>{cid});

    // Without `replace`, a watch adds.
    (void)rig.watch(cid, records({"T_WatchRow"}));
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid, other});
    CHECK(rig.instanceWatchers("T_WatchRowModel", "b") == std::vector<ConnectionId>{cid});
}

TEST_CASE("close_connection_drops_watches", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    auto const other = rig.server->openConnection();
    ::morph::wire::WatchBody body = records({"T_WatchRow"});
    body.instances = {{.modelType = "T_WatchRowModel", .primary = "a"}};
    (void)rig.watch(cid, body);
    (void)rig.watch(other, records({"T_WatchRow"}));

    rig.server->closeConnection(cid);

    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{other});
    CHECK(rig.instanceWatchers("T_WatchRowModel", "a").empty());

    // A closed connection takes no new watches.
    auto const late = rig.send(cid, ::morph::wire::kWatchKind, records({"T_WatchRow"}));
    CHECK(late.kind == "err");
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{other});
}

TEST_CASE("watch_before_hello_is_stored", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    (void)rig.watch(cid, records({"T_WatchRow"}));

    CHECK_FALSE(rig.onStrand([&](auto const& /*table*/) { return rig.server->eventsNegotiated(cid); }));
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
}

TEST_CASE("write_failure_drops_watches", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    rig.server->setConnectionWriter(cid, {.write = [](std::string const&) { throw std::runtime_error("socket gone"); },
                                          .backlog = [] { return std::size_t{0}; }});
    (void)rig.watch(cid, records({"T_WatchRow"}));
    REQUIRE(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});

    rig.server->post(cid, ::morph::wire::encode(::morph::wire::makeEvent(::morph::wire::kChangesTopic, "{}")));

    CHECK(rig.recordWatchers("T_WatchRow").empty());
}

TEST_CASE("unscoped_watch_refused", "[push][watch]") {
    Rig rig;

    auto const reply = rig.send(ConnectionId{0}, ::morph::wire::kWatchKind, records({"T_WatchRow"}));
    CHECK(reply.kind == "err");
    auto const unwatch = rig.send(ConnectionId{0}, ::morph::wire::kUnwatchKind, records({"T_WatchRow"}));
    CHECK(unwatch.kind == "err");
    CHECK(rig.recordWatchers("T_WatchRow").empty());
}

TEST_CASE("record_admission_cached_per_principal", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    (void)rig.watch(cid, records({"T_WatchRow"}));
    int const afterFirst = rig.guard->authorizeCalls.load();
    REQUIRE(afterFirst > 0);
    (void)rig.watch(cid, records({"T_WatchRow"}));
    CHECK(rig.guard->authorizeCalls.load() == afterFirst);

    // A caller with no verified principal is judged every time.
    auto const anonymous = rig.server->openConnection();
    (void)rig.watch(anonymous, records({"T_WatchRow"}), "");
    int const afterAnonymous = rig.guard->authorizeCalls.load();
    CHECK(afterAnonymous > afterFirst);
    (void)rig.watch(anonymous, records({"T_WatchRow"}), "");
    CHECK(rig.guard->authorizeCalls.load() > afterAnonymous);

    // Once the principal's watches are gone, so is its cached answer.
    rig.server->closeConnection(cid);
    auto const again = rig.server->openConnection();
    (void)rig.watch(again, records({"T_WatchRow"}));
    CHECK(rig.guard->authorizeCalls.load() > afterAnonymous + 1);
}

TEST_CASE("admission_cache_keys_on_the_token", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    auto const scoped = rig.server->openConnection();

    // alice's full token is admitted, and the answer cached while she watches.
    CHECK(rig.watch(cid, records({"T_WatchRow"}), "alice").refusedRecords.empty());
    ::morph::wire::WatchBody body = records({"T_WatchRow"});
    body.instances = {{.modelType = "T_WatchRowModel", .primary = "a"}};
    CHECK(rig.watch(cid, body, "alice").refusedInstances.empty());

    // Her scoped token verifies to the same principal but carries other claims: judged on its own.
    auto const reply = rig.watch(scoped, body, "alice:scoped");
    CHECK(reply.refusedRecords == std::vector<std::string>{"T_WatchRow"});
    REQUIRE(reply.refusedInstances.size() == 1U);
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
}

TEST_CASE("instance_topic_needs_a_runnable_action", "[push][watch]") {
    Rig rig{std::make_shared<AuthorizeOnly>()};
    auto const cid = rig.server->openConnection();

    ::morph::wire::WatchBody body = instance(std::string{kSecretModel}, "k");
    body.instances.push_back({.modelType = "T_WatchRowModel", .primary = "k"});
    auto const reply = rig.watch(cid, body);

    REQUIRE(reply.refusedInstances.size() == 1U);
    CHECK(reply.refusedInstances.front().modelType == kSecretModel);
    CHECK(rig.instanceWatchers(kSecretModel, "k").empty());
    CHECK(rig.instanceWatchers("T_WatchRowModel", "k") == std::vector<ConnectionId>{cid});
}

TEST_CASE("instance_topic_of_unregistered_type_refused", "[push][watch]") {
    Rig rig{std::make_shared<AuthorizeOnly>()};
    auto const cid = rig.server->openConnection();

    auto const reply = rig.watch(cid, instance("T_WatchNoSuchModel", "k"));

    REQUIRE(reply.refusedInstances.size() == 1U);
    CHECK(reply.refusedInstances.front().modelType == "T_WatchNoSuchModel");
    CHECK(rig.instanceWatchers("T_WatchNoSuchModel", "k").empty());
}

TEST_CASE("instance_admission_asks_without_instance_or_owner", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    (void)rig.watch(cid, instance("T_WatchRowModel", "k"));

    std::scoped_lock const lock{rig.guard->mtx};
    REQUIRE(rig.guard->instanceQuestions.size() == 1U);
    auto const& asked = rig.guard->instanceQuestions.front();
    CHECK(asked.modelType == "T_WatchRowModel");
    CHECK(asked.actionType.empty());
    CHECK(asked.modelId == 0U);
    CHECK(asked.owner.empty());
}

TEST_CASE("connection_watch_cap", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    ::morph::wire::WatchBody full;
    for (std::size_t index = 0; index < ::morph::wire::kMaxWatchTopics; ++index) {
        full.instances.push_back({.modelType = "T_WatchRowModel", .primary = std::to_string(index)});
    }
    CHECK(rig.watch(cid, full).refusedInstances.empty());
    CHECK(rig.onStrand([cid](auto const& table) { return table.topicCount(cid); }) == ::morph::wire::kMaxWatchTopics);

    // At the cap, a new topic is refused; one already watched is not.
    ::morph::wire::WatchBody more = records({"T_WatchRow"});
    more.instances = {{.modelType = "T_WatchRowModel", .primary = "0"}};
    auto const refused = rig.watch(cid, more);
    CHECK(refused.refusedRecords == std::vector<std::string>{"T_WatchRow"});
    CHECK(refused.refusedInstances.empty());
    CHECK(rig.recordWatchers("T_WatchRow").empty());

    // A topic freed by unwatch makes room again.
    CHECK(rig.send(cid, ::morph::wire::kUnwatchKind, instance("T_WatchRowModel", "0")).kind == "ok");
    CHECK(rig.watch(cid, records({"T_WatchRow"})).refusedRecords.empty());
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
    CHECK(rig.onStrand([cid](auto const& table) { return table.topicCount(cid); }) == ::morph::wire::kMaxWatchTopics);
}

TEST_CASE("duplicates_in_one_body_judged_once", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    ::morph::wire::WatchBody body = records({"T_WatchRow", "T_WatchSecret", "T_WatchRow", "T_WatchSecret"});
    body.instances = {{.modelType = std::string{kSecretModel}, .primary = "k"},
                      {.modelType = "T_WatchRowModel", .primary = "k"},
                      {.modelType = std::string{kSecretModel}, .primary = "k"},
                      {.modelType = "T_WatchRowModel", .primary = "k"}};
    auto const reply = rig.watch(cid, body);

    CHECK(reply.refusedRecords == std::vector<std::string>{"T_WatchSecret"});
    REQUIRE(reply.refusedInstances.size() == 1U);
    CHECK(reply.refusedInstances.front().modelType == kSecretModel);
    CHECK(rig.onStrand([cid](auto const& table) { return table.topicCount(cid); }) == 2U);
}

TEST_CASE("replace_with_refused_topics", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    (void)rig.watch(cid, records({"T_WatchRow"}));

    ::morph::wire::WatchBody full = records({"T_WatchSecret"}, true);
    full.instances = {{.modelType = "T_WatchRowModel", .primary = "a"}};
    auto const reply = rig.watch(cid, full);

    CHECK(reply.refusedRecords == std::vector<std::string>{"T_WatchSecret"});
    CHECK(rig.recordWatchers("T_WatchRow").empty());
    CHECK(rig.recordWatchers("T_WatchSecret").empty());
    CHECK(rig.instanceWatchers("T_WatchRowModel", "a") == std::vector<ConnectionId>{cid});
    CHECK(rig.onStrand([cid](auto const& table) { return table.topicCount(cid); }) == 1U);
}

TEST_CASE("unwatch_of_unwatched_topic_is_ok", "[push][watch]") {
    Rig rig;
    auto const bare = rig.server->openConnection();
    auto const cid = rig.server->openConnection();
    (void)rig.watch(cid, records({"T_WatchRow"}));

    CHECK(rig.send(bare, ::morph::wire::kUnwatchKind, records({"T_WatchRow"})).kind == "ok");
    CHECK(rig.send(cid, ::morph::wire::kUnwatchKind, instance("T_WatchRowModel", "never")).kind == "ok");
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
}

// ── The principal baseline: a connection's watches belong to one principal ───

namespace {

/// Sends a `schemas` for the row model on @p cid, signed with @p token: a kind
/// that authorises and is not a watch, so it changes no watch of its own.
::morph::wire::Envelope describe(Rig& rig, ConnectionId cid, std::string const& token) {
    ::morph::wire::Envelope env;
    env.kind = "schemas";
    env.callId = 9;
    env.typeId = "T_WatchRowModel";
    env.session.token = token;
    return ::morph::wire::decode(rig.server->handleInline(::morph::wire::encode(env), cid));
}

/// Sends an `execute` of @p actionType on @p modelId of @p modelType through
/// @p cid, signed with @p token, and waits for the reply.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a model type, then an action type; swapped, the server refuses an unknown model.
::morph::wire::Envelope executeOn(Rig& rig, ConnectionId cid, std::string_view modelType, std::string_view actionType,
                                  std::uint64_t modelId, std::string const& token) {
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 11;
    env.modelId = modelId;
    env.modelType = std::string{modelType};
    env.actionType = std::string{actionType};
    env.body = R"({"limit":1})";
    env.session.token = token;
    auto waiter = std::make_shared<::morph::testing::WaitReply>();
    rig.server->handle(::morph::wire::encode(env), [waiter](std::string const& msg) { (*waiter)(msg); }, cid);
    REQUIRE(waiter->await());
    return waiter->env;
}

/// Sends a core `hello` on @p cid, signed with @p token, and returns its reply's kind.
std::string hello(Rig& rig, ConnectionId cid, std::string const& token) {
    ::morph::wire::Envelope env = ::morph::wire::makeHello();
    env.session.token = token;
    return ::morph::wire::decode(rig.server->handleInline(::morph::wire::encode(env), cid)).kind;
}

}  // namespace

TEST_CASE("envelope_under_other_principal_drops_watches", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    auto const other = rig.server->openConnection();
    ::morph::wire::WatchBody body = records({"T_WatchRow"});
    body.instances = {{.modelType = "T_WatchRowModel", .primary = "a"}};
    (void)rig.watch(cid, body, "alice");
    (void)rig.watch(other, records({"T_WatchRow"}), "alice");

    // Any kind that authorises compares, not only `watch`.
    CHECK(describe(rig, cid, "bob").kind == "ok");
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{other});
    CHECK(rig.instanceWatchers("T_WatchRowModel", "a").empty());

    // bob is the baseline now: his watch stays while he sends, and goes when alice sends again.
    (void)rig.watch(cid, instance("T_WatchRowModel", "b"), "bob");
    CHECK(describe(rig, cid, "bob").kind == "ok");
    CHECK(rig.instanceWatchers("T_WatchRowModel", "b") == std::vector<ConnectionId>{cid});
    (void)rig.watch(cid, records({"T_WatchRow"}), "alice");
    CHECK(rig.instanceWatchers("T_WatchRowModel", "b").empty());
    // A `watch` under the new principal drops the old set before it adds its own.
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid, other});
}

TEST_CASE("unauthenticated_envelope_drops_watches", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    (void)rig.watch(cid, records({"T_WatchRow"}), "alice");
    REQUIRE(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});

    // A token `authenticate` refuses is stamped with no principal, which is not alice.
    (void)describe(rig, cid, "");

    CHECK(rig.recordWatchers("T_WatchRow").empty());
}

TEST_CASE("hello_does_not_reset_baseline", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    // A `hello` first, under another principal, sets no baseline...
    REQUIRE(hello(rig, cid, "bob") == "ok");
    (void)rig.watch(cid, records({"T_WatchRow"}), "alice");
    CHECK(describe(rig, cid, "alice").kind == "ok");
    REQUIRE(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});

    // ...and one after the watches, under another principal or none, drops none.
    REQUIRE(hello(rig, cid, "bob") == "ok");
    REQUIRE(hello(rig, cid, "") == "ok");
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
    CHECK(describe(rig, cid, "alice").kind == "ok");
    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
}

TEST_CASE("same_principal_new_token_keeps_watches", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    (void)rig.watch(cid, records({"T_WatchRow"}), "alice");

    // A refreshed token verifies to the same principal: the baseline holds.
    CHECK(describe(rig, cid, "alice:refreshed").kind == "ok");

    CHECK(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});
    auto const token = rig.onStrand([cid](auto const& table) -> std::optional<std::string> {
        auto const* watch = table.watchOf(cid, "T_WatchRow");
        return watch == nullptr ? std::nullopt : std::optional{watch->context.token};
    });
    CHECK(token == std::optional<std::string>{"alice"});
}

TEST_CASE("first_stamp_sets_baseline_even_when_unauthenticated", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();

    // The first stamped envelope carries no valid token: its empty principal is the baseline.
    (void)rig.watch(cid, records({"T_WatchRow"}), "");
    REQUIRE(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});

    CHECK(describe(rig, cid, "alice").kind == "ok");

    CHECK(rig.recordWatchers("T_WatchRow").empty());
}

TEST_CASE("refused_execute_still_drops_watches", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    (void)rig.watch(cid, records({"T_WatchRow"}), "alice");
    REQUIRE(rig.recordWatchers("T_WatchRow") == std::vector<ConnectionId>{cid});

    // Signed out, the client sends only executes, each refused at `authorize`.
    auto const reply = executeOn(rig, cid, kSecretModel, "T_WatchListSecrets", 1, "");
    CHECK(reply.kind == "err");
    CHECK(reply.message == "unauthorized");

    CHECK(rig.recordWatchers("T_WatchRow").empty());
}

TEST_CASE("execute_authenticates_once", "[push][watch]") {
    Rig rig;
    auto const cid = rig.server->openConnection();
    auto registerRow = ::morph::wire::makeRegister("T_WatchRowModel");
    registerRow.session.token = "alice";
    auto const registered = ::morph::wire::decode(rig.server->handleInline(::morph::wire::encode(registerRow), cid));
    REQUIRE(registered.kind == "ok");

    int const before = rig.guard->authenticateCalls.load();
    CHECK(executeOn(rig, cid, "T_WatchRowModel", "T_WatchListRows", registered.modelId, "alice").kind == "ok");
    CHECK(rig.guard->authenticateCalls.load() == before + 1);

    CHECK(executeOn(rig, cid, kSecretModel, "T_WatchListSecrets", 1, "alice").kind == "err");
    CHECK(rig.guard->authenticateCalls.load() == before + 2);
}

// ── Fan-out: what a successful execute tells the watching connections ───────

namespace {

constexpr std::string_view kFanModel = "T_FanModel";
constexpr std::string_view kFanHello = "t-fan-hello";

/// Negotiates events for the connection a `t-fan-hello` arrives on, as the UI
/// service's `ui-hello` does.
class FanHello final : public ::morph::backend::IEnvelopeService {
public:
    using IEnvelopeService::handle;

    [[nodiscard]] bool serves(std::string_view kind) const override { return kind == kFanHello; }

    [[nodiscard]] std::string handle(::morph::wire::Envelope const& request,
                                     ::morph::session::IAuthorizer const& /*authorizer*/) override {
        return ::morph::wire::encode(::morph::wire::makeOk(request.callId));
    }

    [[nodiscard]] std::string handle(::morph::wire::Envelope const& request,
                                     ::morph::session::IAuthorizer const& authorizer,
                                     ::morph::backend::ConnectionFacts& facts) override {
        facts.events = true;
        return handle(request, authorizer);
    }
};

/// What the server wrote to one connection's writer: events only, since
/// replies go to the reply callback.
struct EventWire {
    std::mutex mtx;
    std::vector<std::string> sent;
    /// What `backlog()` reports; the test raises it to hold events back.
    std::atomic<std::size_t> backlog{0};

    ::morph::backend::ConnectionWriter writer() {
        return {.write =
                    [this](std::string frame) {
                        std::scoped_lock const lock{mtx};
                        sent.push_back(std::move(frame));
                    },
                .backlog = [this] { return backlog.load(); }};
    }

    std::vector<std::string> snapshot() {
        std::scoped_lock const lock{mtx};
        return sent;
    }

    /// The topic of every event received, in order.
    std::vector<std::string> topics() {
        std::vector<std::string> names;
        for (auto const& frame : snapshot()) {
            auto const env = ::morph::wire::decode(frame);
            REQUIRE(env.kind == ::morph::wire::kEventKind);
            ::morph::wire::EventBody event;
            REQUIRE_FALSE(glz::read_json(event, env.body));
            names.push_back(event.topic);
        }
        return names;
    }

    /// How many `resync` events were received.
    std::size_t resyncs() {
        return static_cast<std::size_t>(std::ranges::count(topics(), ::morph::wire::kResyncTopic));
    }

    /// The `changes` payloads received, decoded; `resync` events are skipped.
    std::vector<::morph::wire::ChangesBody> changes() {
        std::vector<::morph::wire::ChangesBody> bodies;
        for (auto const& frame : snapshot()) {
            auto const env = ::morph::wire::decode(frame);
            REQUIRE(env.kind == ::morph::wire::kEventKind);
            ::morph::wire::EventBody event;
            REQUIRE_FALSE(glz::read_json(event, env.body));
            if (event.topic == ::morph::wire::kResyncTopic) {
                continue;
            }
            REQUIRE(event.topic == ::morph::wire::kChangesTopic);
            auto body = ::morph::wire::readChangesBody(event.payload.str);
            REQUIRE(body);
            bodies.push_back(std::move(*body));
        }
        return bodies;
    }
};

struct FanRig {
    ::morph::exec::ThreadPoolExecutor pool{2};
    std::shared_ptr<RemoteServer> server;
    std::map<ConnectionId, std::unique_ptr<EventWire>> wires;

    /// @p coalesceWindow defaults to zero, so each fan-out's event is written
    /// before its strand task ends; the coalescing cases pass their own.
    explicit FanRig(std::chrono::milliseconds executeTimeout = std::chrono::milliseconds{0},
                    std::shared_ptr<::morph::session::IAuthorizer> authorizer = nullptr,
                    std::chrono::milliseconds coalesceWindow = std::chrono::milliseconds{0},
                    std::function<void(::morph::backend::ServerConfig&)> const& configure = {}) {
        ::morph::backend::ServerConfig config;
        config.limits.executeTimeout = executeTimeout;
        config.coalesceWindow = coalesceWindow;
        if (configure) {
            configure(config);
        }
        config.services.push_back(std::make_shared<FanHello>());
        server = authorizer ? std::make_shared<RemoteServer>(pool, std::move(authorizer), std::move(config))
                            : std::make_shared<RemoteServer>(pool, std::move(config));
    }

    /// Opens a connection with a writer, negotiating events when @p events.
    ConnectionId connect(bool events = true) {
        auto const cid = server->openConnection();
        auto& wire = wires[cid];
        wire = std::make_unique<EventWire>();
        server->setConnectionWriter(cid, wire->writer());
        if (events) {
            ::morph::wire::Envelope hello;
            hello.kind = std::string{kFanHello};
            hello.callId = 1;
            REQUIRE(::morph::wire::decode(server->handleInline(::morph::wire::encode(hello), cid)).kind == "ok");
        }
        return cid;
    }

    EventWire& wire(ConnectionId cid) { return *wires.at(cid); }

    void watch(ConnectionId cid, ::morph::wire::WatchBody const& body, std::string const& token = {},
               std::string_view kind = ::morph::wire::kWatchKind) {
        ::morph::wire::Envelope env;
        env.kind = std::string{kind};
        env.callId = 2;
        env.session.token = token;
        env.body = glz::write_json(body).value_or(std::string{});
        auto const reply = ::morph::wire::decode(server->handleInline(::morph::wire::encode(env), cid));
        REQUIRE(reply.kind == "ok");
        auto const parsed = ::morph::wire::readWatchReply(reply.body);
        REQUIRE(parsed);
        REQUIRE(parsed->refusedRecords.empty());
        REQUIRE(parsed->refusedInstances.empty());
    }

    /// Registers a private instance on @p cid, or a keyed shared one when @p primary is set.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a key, then an optional token; swapped, the register is refused.
    std::uint64_t create(ConnectionId cid, std::string const& primary = {}, std::string const& token = {}) {
        auto env = primary.empty() ? ::morph::wire::makeRegister(std::string{kFanModel})
                                   : ::morph::wire::makeRegisterShared(std::string{kFanModel}, primary);
        env.session.token = token;
        auto const reply = ::morph::wire::decode(server->handleInline(::morph::wire::encode(env), cid));
        REQUIRE(reply.kind == "ok");
        REQUIRE(reply.modelId != 0U);
        return reply.modelId;
    }

    /// Executes @p actionType with @p body on @p instance through @p connection
    /// and waits for the reply.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters): the envelope's fields in wire order; swapped, the server refuses it.
    ::morph::wire::Envelope execute(ConnectionId connection, std::uint64_t instance, std::string_view actionType,
                                    std::string body, std::string const& token = {}) {
        // NOLINTEND(bugprone-easily-swappable-parameters)
        ::morph::wire::Envelope env;
        env.kind = "execute";
        env.session.token = token;
        env.callId = 9;
        env.modelId = instance;
        env.modelType = std::string{kFanModel};
        env.actionType = std::string{actionType};
        env.body = std::move(body);
        auto waiter = std::make_shared<::morph::testing::WaitReply>();
        server->handle(::morph::wire::encode(env), [waiter](std::string const& msg) { (*waiter)(msg); }, connection);
        REQUIRE(waiter->await());
        return waiter->env;
    }

    /// Runs @p batch through `fanOut` in one server-strand task, as executes
    /// on @p caller, and waits for it.
    void fanOut(std::vector<::morph::effects::Changes> batch, ConnectionId caller, std::string const& principal = {}) {
        std::latch done{1};
        server->strand().post([&] {
            for (auto& changes : batch) {
                server->fanOut(std::move(changes), caller, principal);
            }
            done.count_down();
        });
        done.wait();
    }

    /// Runs every task already posted to the server strand.
    void flush() {
        std::latch done{1};
        server->strand().post([&done] { done.count_down(); });
        done.wait();
    }

    /// The connections watching record type @p record, read on the server strand.
    std::vector<ConnectionId> recordWatchers(std::string_view record) {
        std::vector<ConnectionId> watchers;
        std::latch done{1};
        server->strand().post([&] {
            watchers = server->watchTable().watchersOf(record);
            done.count_down();
        });
        done.wait();
        return watchers;
    }

    /// The connections watching `(modelType, primary)`, read on the server strand.
    std::vector<ConnectionId> instanceWatchers(std::string_view modelType, std::string_view primary) {
        std::vector<ConnectionId> watchers;
        std::latch done{1};
        server->strand().post([&] {
            watchers = server->watchTable().watchersOf(modelType, primary);
            done.count_down();
        });
        done.wait();
        return watchers;
    }
};

/// The keys of @p change, as raw JSON text.
std::vector<std::string> keysOf(::morph::effects::RecordChange const& change) {
    std::vector<std::string> keys;
    if (change.keys) {
        for (auto const& key : *change.keys) {
            keys.push_back(key.str);
        }
    }
    return keys;
}

}  // namespace

TEST_CASE("two_watchers_both_receive_caller_included", "[push][watch]") {
    FanRig rig;
    auto const caller = rig.connect();
    auto const other = rig.connect();
    rig.watch(caller, records({"T_FanRow"}));
    rig.watch(other, records({"T_FanRow"}));
    auto const mid = rig.create(caller);

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":5})").kind == "ok");
    rig.flush();

    for (auto const cid : {caller, other}) {
        auto const bodies = rig.wire(cid).changes();
        REQUIRE(bodies.size() == 1U);
        REQUIRE(bodies.front().records.size() == 1U);
        CHECK(bodies.front().records.front().record == "T_FanRow");
        CHECK(keysOf(bodies.front().records.front()) == std::vector<std::string>{"5"});
        CHECK(bodies.front().instances.empty());
    }
}

TEST_CASE("changes_event_takes_each_recipients_body_form", "[push][watch][raw-body]") {
    FanRig rig;
    auto const caller = rig.connect();
    auto const raw = rig.connect();
    auto const escaped = rig.connect();
    auto hello =
        ::morph::wire::makeHello(::morph::wire::kProtocolVersion, {std::string{::morph::wire::kCapabilityRawBody}});
    hello.callId = 3;
    REQUIRE(::morph::wire::decode(rig.server->handleInline(::morph::wire::encode(hello), raw)).kind == "ok");
    for (auto const cid : {caller, raw, escaped}) {
        rig.watch(cid, records({"T_FanRow"}));
    }
    auto const mid = rig.create(caller);

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":5})").kind == "ok");
    rig.flush();

    // One fan-out, sent the same topics: the raw recipient reads the event's
    // body as a JSON object, the others as an escaped string, and all three
    // decode to the same changes.
    auto const framesOf = [&rig](ConnectionId cid) {
        auto frames = rig.wire(cid).snapshot();
        REQUIRE(frames.size() == 1U);
        return frames.front();
    };
    CHECK(framesOf(raw).contains(R"("body":{"topic":"changes")"));
    CHECK(framesOf(escaped).contains(R"("body":"{\"topic\":\"changes\")"));
    CHECK(framesOf(caller).contains(R"("body":"{\"topic\":\"changes\")"));
    for (auto const cid : {caller, raw, escaped}) {
        auto const bodies = rig.wire(cid).changes();
        REQUIRE(bodies.size() == 1U);
        REQUIRE(bodies.front().records.size() == 1U);
        CHECK(keysOf(bodies.front().records.front()) == std::vector<std::string>{"5"});
    }
}

TEST_CASE("unwatched_type_posts_nothing", "[push][watch]") {
    FanRig rig;
    auto const caller = rig.connect();
    auto const other = rig.connect();
    rig.watch(other, records({"T_FanOther"}));
    auto const mid = rig.create(caller);

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":5})").kind == "ok");
    // A reader changes nothing, so it posts nothing either.
    CHECK(rig.execute(caller, mid, "T_FanListOthers", R"({"limit":1})").kind == "ok");
    rig.flush();

    CHECK(rig.wire(caller).snapshot().empty());
    CHECK(rig.wire(other).snapshot().empty());
}

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("fan_out_recipients_counts_the_connections_each_fan_out_addresses", "[push][watch][observability]") {
    ::morph::observe::ScopedObserveOverride const guard;
    std::mutex mtx;
    std::vector<double> sizes;
    ::morph::observe::setMetricSink([&](::morph::observe::MetricEvent const& evt) {
        if (evt.metric == ::morph::observe::Metric::fanOutRecipients) {
            std::scoped_lock const lock{mtx};
            sizes.push_back(evt.value);
        }
    });
    // The samples since the last call. The server's own time-fact fan-outs
    // reach nobody here and can land in any window, as zeros.
    auto const taken = [&] {
        std::scoped_lock const lock{mtx};
        return std::exchange(sizes, {});
    };
    FanRig rig;
    auto const caller = rig.connect();
    auto const other = rig.connect();
    auto const bystander = rig.connect();
    rig.watch(caller, records({"T_FanRow"}));
    rig.watch(other, records({"T_FanRow"}));
    rig.watch(bystander, records({"T_FanOther"}));
    auto const mid = rig.create(caller);
    static_cast<void>(taken());

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":5})").kind == "ok");
    rig.flush();
    auto const edited = taken();
    CHECK(std::ranges::count(edited, 2.0) == 1);
    CHECK(std::ranges::count(edited, 0.0) == std::ssize(edited) - 1);

    // A change nobody watches is still a fan-out, of size zero.
    ::morph::effects::Changes unwatched;
    ::morph::effects::detail::addRecordChange(unwatched, "T_WatchRow", std::nullopt);
    std::vector<::morph::effects::Changes> batch;
    batch.push_back(std::move(unwatched));
    rig.fanOut(std::move(batch), 0);
    auto const nobody = taken();
    CHECK_FALSE(nobody.empty());
    CHECK(std::ranges::count(nobody, 0.0) == std::ssize(nobody));
}
#endif  // MORPH_OBSERVABILITY_DISABLED

TEST_CASE("unnegotiated_connection_receives_nothing", "[push][watch]") {
    FanRig rig;
    auto const negotiated = rig.connect();
    auto const silent = rig.connect(false);
    rig.watch(negotiated, records({"T_FanRow"}));
    rig.watch(silent, records({"T_FanRow"}));
    auto const mid = rig.create(silent);

    CHECK(rig.execute(silent, mid, "T_FanEdit", R"({"id":3})").kind == "ok");
    rig.flush();

    CHECK(rig.wire(silent).snapshot().empty());
    CHECK(rig.wire(negotiated).changes().size() == 1U);
}

TEST_CASE("private_instance_change_only_to_owner", "[push][watch]") {
    FanRig rig;
    auto const owner = rig.connect();
    auto const stranger = rig.connect();
    auto const mid = rig.create(owner);
    // The stranger watches a keyed topic of the same type; a private instance
    // never matches it.
    rig.watch(stranger, instance(std::string{kFanModel}, "k"));

    // Run by a connection that does not own the instance: the owner is told,
    // the caller is not.
    CHECK(rig.execute(stranger, mid, "T_FanTouch", R"({"by":1})").kind == "ok");
    CHECK(rig.execute(owner, mid, "T_FanTouch", R"({"by":1})").kind == "ok");
    rig.flush();

    CHECK(rig.wire(stranger).snapshot().empty());
    auto const bodies = rig.wire(owner).changes();
    REQUIRE(bodies.size() == 2U);
    for (auto const& body : bodies) {
        CHECK(body.records.empty());
        REQUIRE(body.instances.size() == 1U);
        CHECK(body.instances.front().modelType == kFanModel);
        CHECK(body.instances.front().primary.empty());
        CHECK(body.instances.front().instance == mid);
    }
}

TEST_CASE("keyed_instance_created_later_reaches_watcher", "[push][watch]") {
    FanRig rig;
    auto const watcher = rig.connect();
    auto const caller = rig.connect();
    auto const bystander = rig.connect();
    // Watched before any connection has created the instance.
    rig.watch(watcher, instance(std::string{kFanModel}, "k1"));
    rig.watch(bystander, instance(std::string{kFanModel}, "k2"));

    auto const mid = rig.create(caller, "k1");
    CHECK(rig.execute(caller, mid, "T_FanTouch", R"({"by":2})").kind == "ok");
    rig.flush();

    auto const bodies = rig.wire(watcher).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().instances.size() == 1U);
    CHECK(bodies.front().instances.front().modelType == kFanModel);
    CHECK(bodies.front().instances.front().primary == "k1");
    CHECK(bodies.front().instances.front().instance == mid);
    // The caller does not watch the key, and a keyed instance has no owner to tell.
    CHECK(rig.wire(caller).snapshot().empty());
    CHECK(rig.wire(bystander).snapshot().empty());
}

TEST_CASE("timed_out_call_still_reaches_caller_as_event", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{10}};
    auto const caller = rig.connect();
    rig.watch(caller, records({"T_FanRow"}));
    auto const mid = rig.create(caller);

    auto const reply = rig.execute(caller, mid, "T_FanSlowEdit", R"({"id":8,"delayMs":300})");
    REQUIRE(reply.kind == "err");
    CHECK(reply.message == "timeout");
    CHECK(rig.wire(caller).snapshot().empty());

    // The handler finishes after the timeout answered; its change still arrives.
    REQUIRE(::morph::testing::waitUntil([&] { return !rig.wire(caller).snapshot().empty(); }));
    auto const bodies = rig.wire(caller).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().records.size() == 1U);
    CHECK(keysOf(bodies.front().records.front()) == std::vector<std::string>{"8"});
}

TEST_CASE("failed_execute_posts_nothing", "[push][watch]") {
    FanRig rig;
    auto const caller = rig.connect();
    auto const other = rig.connect();
    rig.watch(caller, records({"T_FanRow"}));
    rig.watch(other, records({"T_FanRow"}));
    auto const mid = rig.create(caller);

    CHECK(rig.execute(caller, mid, "T_FanFail", R"({"id":5})").kind == "err");
    rig.flush();

    CHECK(rig.wire(caller).snapshot().empty());
    CHECK(rig.wire(other).snapshot().empty());
}

TEST_CASE("execute_under_other_principal_drops_watches_before_its_fanout", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, std::make_shared<SecretGuard>()};
    auto const shared = rig.connect();
    auto const other = rig.connect();
    rig.watch(shared, records({"T_FanRow"}), "alice");
    rig.watch(other, records({"T_FanRow"}), "alice");
    auto const mid = rig.create(shared, {}, "alice");

    // bob executes on alice's connection: admitted, and its change fans out...
    CHECK(rig.execute(shared, mid, "T_FanEdit", R"({"id":5})", "bob").kind == "ok");
    rig.flush();

    // ...to the connection still watching, but not to the watch bob's execute dropped.
    CHECK(rig.wire(other).changes().size() == 1U);
    CHECK(rig.wire(shared).changes().empty());
    CHECK(rig.wire(shared).resyncs() == 1U);
    CHECK(rig.wire(other).resyncs() == 0U);
    CHECK(rig.recordWatchers("T_FanRow") == std::vector<ConnectionId>{other});
}

namespace {

/// The principal a token names: the token up to a `:`.
std::string principalOf(std::string_view token) { return std::string{token.substr(0, token.find(':'))}; }

/// An authorizer whose answers a test changes between a watch and a send.
///
/// A token names its principal as `SecretGuard`'s does, and `authorize` reads
/// the principal from the token, so it tells callers apart whether or not it
/// authenticates.
struct FlipGuard final : ::morph::session::IAuthorizer {
    mutable std::mutex mtx;
    /// Whether `authenticate` vouches for any token at all.
    bool authenticates = true;
    /// Tokens `authenticate` refuses, as an expired one is.
    std::set<std::string, std::less<>> expired;
    /// `principal/actionType` pairs `authorize` refuses.
    std::set<std::string, std::less<>> deniedActions;
    /// Principals `authorizeInstance` refuses.
    std::set<std::string, std::less<>> deniedInstances;
    /// Tokens whose `authenticate` throws, as an authorizer may for a token it cannot check.
    std::set<std::string, std::less<>> throwing;
    /// Principals for whom `authorize` throws instead of admitting: only a refusal is answered.
    std::set<std::string, std::less<>> throwInsteadOfAdmitting;

    void expire(std::string token) {
        std::scoped_lock const lock{mtx};
        expired.insert(std::move(token));
    }
    void deny(std::string const& principal, std::string_view actionType) {
        std::scoped_lock const lock{mtx};
        deniedActions.insert(principal + "/" + std::string{actionType});
    }
    void allow(std::string const& principal, std::string_view actionType) {
        std::scoped_lock const lock{mtx};
        deniedActions.erase(principal + "/" + std::string{actionType});
    }
    void denyInstances(std::string principal) {
        std::scoped_lock const lock{mtx};
        deniedInstances.insert(std::move(principal));
    }

    [[nodiscard]] bool authorize(const ::morph::session::Context& ctx, std::string_view /*modelType*/,
                                 std::string_view actionType) const override {
        std::scoped_lock const lock{mtx};
        bool const admitted = !deniedActions.contains(principalOf(ctx.token) + "/" + std::string{actionType});
        if (admitted && throwInsteadOfAdmitting.contains(principalOf(ctx.token))) {
            throw std::runtime_error("authorizer failed");
        }
        return admitted;
    }
    [[nodiscard]] std::optional<std::string> authenticate(const ::morph::session::Context& ctx) const override {
        std::scoped_lock const lock{mtx};
        if (throwing.contains(ctx.token)) {
            throw std::runtime_error("token cannot be checked");
        }
        if (!authenticates || ctx.token.empty() || expired.contains(ctx.token)) {
            return std::nullopt;
        }
        return principalOf(ctx.token);
    }
    [[nodiscard]] bool authorizeInstance(const ::morph::session::Context& ctx, std::string_view /*modelType*/,
                                         std::string_view /*actionType*/, std::uint64_t /*modelId*/,
                                         std::string_view /*ownerPrincipal*/) const override {
        std::scoped_lock const lock{mtx};
        return !deniedInstances.contains(principalOf(ctx.token));
    }
};

/// The actions that hold `T_FanRow` and write it.
constexpr std::array<std::string_view, 3> kFanRowWriters{"T_FanEdit", "T_FanSlowEdit", "T_FanFail"};

}  // namespace

TEST_CASE("expired_watch_dropped_at_send", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    rig.watch(caller, records({"T_FanRow"}), "alice");
    rig.watch(watcher, records({"T_FanRow"}), "carol");
    auto const mid = rig.create(caller, {}, "alice");

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":1})", "alice").kind == "ok");
    rig.flush();
    REQUIRE(rig.wire(watcher).changes().size() == 1U);

    // carol's token expires; nothing she sends tells the server, so only the
    // send-time check can notice.
    guard->expire("carol");
    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":2})", "alice").kind == "ok");
    rig.flush();

    CHECK(rig.wire(watcher).changes().size() == 1U);
    CHECK(rig.wire(caller).changes().size() == 2U);
    CHECK(rig.recordWatchers("T_FanRow") == std::vector<ConnectionId>{caller});
    // carol is told once, after the event she did receive, and the caller not at all.
    CHECK(rig.wire(watcher).topics() == std::vector<std::string>{"changes", "resync"});
    CHECK(rig.wire(caller).resyncs() == 0U);
}

TEST_CASE("an authorizer that throws for one watcher drops that watcher only; later connections still get the change",
          "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const failing = rig.connect();
    auto const later = rig.connect();
    rig.watch(caller, records({"T_FanRow"}), "alice");
    rig.watch(failing, records({"T_FanRow"}), "carol");
    rig.watch(later, records({"T_FanRow"}), "dave");
    auto const mid = rig.create(caller, {}, "alice");
    {
        std::scoped_lock const lock{guard->mtx};
        guard->throwing.insert("carol");
    }

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":1})", "alice").kind == "ok");
    rig.flush();

    // A throw is a failed check: carol's watch goes and she is told once; the connection after hers is unaffected.
    CHECK(rig.wire(later).changes().size() == 1U);
    CHECK(rig.wire(later).resyncs() == 0U);
    CHECK(rig.wire(failing).changes().empty());
    CHECK(rig.wire(failing).resyncs() == 1U);
    CHECK(rig.recordWatchers("T_FanRow") == std::vector<ConnectionId>{caller, later});
}
// Mutation: let a throw in a watch's admission leave handleWatch without forgetting the idle session -> the refusal
// cached before the throw answers the next watch, after the right was given.
TEST_CASE("a watch that fails half way keeps none of its cached answers", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    guard->deny("rita", "T_FanListRows");
    for (auto const writer : kFanRowWriters) {
        guard->deny("rita", writer);
    }
    {
        std::scoped_lock const lock{guard->mtx};
        guard->throwInsteadOfAdmitting.insert("rita");
    }
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const reader = rig.connect();
    auto const watchAs = [&](std::vector<std::string> names) {
        ::morph::wire::Envelope env;
        env.kind = std::string{::morph::wire::kWatchKind};
        env.callId = 2;
        env.session.token = "rita";
        env.body = glz::write_json(records(std::move(names))).value_or(std::string{});
        return ::morph::wire::decode(rig.server->handleInline(::morph::wire::encode(env), reader));
    };
    // T_FanRow is refused and that answer cached; T_FanPrivate's check then throws.
    CHECK(watchAs({"T_FanRow", "T_FanPrivate"}).kind == "err");

    {
        std::scoped_lock const lock{guard->mtx};
        guard->throwInsteadOfAdmitting.clear();
    }
    guard->allow("rita", "T_FanListRows");
    auto const again = watchAs({"T_FanRow"});
    REQUIRE(again.kind == "ok");
    auto const parsed = ::morph::wire::readWatchReply(again.body);
    REQUIRE(parsed);
    CHECK(parsed->refusedRecords.empty());
    CHECK(rig.recordWatchers("T_FanRow") == std::vector<ConnectionId>{reader});
}
TEST_CASE("lister_not_writer_still_receives", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    for (auto const writer : kFanRowWriters) {
        guard->deny("rita", writer);
    }
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const reader = rig.connect();
    // rita may list rows but run none of the actions that write them.
    rig.watch(reader, records({"T_FanRow"}), "rita");
    auto const mid = rig.create(caller, {}, "alice");

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":5})", "alice").kind == "ok");
    rig.flush();

    auto const bodies = rig.wire(reader).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().records.size() == 1U);
    CHECK(keysOf(bodies.front().records.front()) == std::vector<std::string>{"5"});
    CHECK(rig.recordWatchers("T_FanRow") == std::vector<ConnectionId>{reader});
}

TEST_CASE("private_keys_stripped_for_other_principals_kept_for_caller", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const sameAlice = rig.connect();
    auto const bob = rig.connect();
    rig.watch(caller, records({"T_FanPrivate", "T_FanRow"}), "alice");
    rig.watch(sameAlice, records({"T_FanPrivate"}), "alice:other");
    rig.watch(bob, records({"T_FanPrivate", "T_FanRow"}), "bob");
    auto const mid = rig.create(caller, {}, "alice");

    CHECK(rig.execute(caller, mid, "T_FanEditPrivate", R"({"id":4})", "alice").kind == "ok");
    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":6})", "alice").kind == "ok");
    rig.flush();

    for (auto const cid : {caller, sameAlice}) {
        auto const bodies = rig.wire(cid).changes();
        REQUIRE_FALSE(bodies.empty());
        REQUIRE(bodies.front().records.size() == 1U);
        CHECK(bodies.front().records.front().record == "T_FanPrivate");
        CHECK(keysOf(bodies.front().records.front()) == std::vector<std::string>{"4"});
    }
    auto const bobBodies = rig.wire(bob).changes();
    REQUIRE(bobBodies.size() == 2U);
    REQUIRE(bobBodies.front().records.size() == 1U);
    // bob learns that the type changed, not which rows.
    CHECK(bobBodies.front().records.front().record == "T_FanPrivate");
    CHECK_FALSE(bobBodies.front().records.front().keys.has_value());
    // A record without privateKeys keeps its keys for every principal.
    REQUIRE(bobBodies.back().records.size() == 1U);
    CHECK(keysOf(bobBodies.back().records.front()) == std::vector<std::string>{"6"});
}

TEST_CASE("refused_after_policy_change_drops_watch", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    // An authorizer that does not authenticate: no principal is verified, so
    // no admission answer is cached and the send-time check asks it afresh.
    // A verified principal's cached answer would stand until its token is
    // refreshed.
    guard->authenticates = false;
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const reader = rig.connect();
    rig.watch(reader, records({"T_FanRow"}), "rita");
    auto const mid = rig.create(caller, {}, "alice");

    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":1})", "alice").kind == "ok");
    rig.flush();
    REQUIRE(rig.wire(reader).changes().size() == 1U);

    // rita loses every action that holds the row record.
    guard->deny("rita", "T_FanListRows");
    for (auto const writer : kFanRowWriters) {
        guard->deny("rita", writer);
    }
    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":2})", "alice").kind == "ok");
    rig.flush();

    CHECK(rig.wire(reader).changes().size() == 1U);
    CHECK(rig.wire(reader).resyncs() == 1U);
    CHECK(rig.recordWatchers("T_FanRow").empty());
}

TEST_CASE("instance_watch_reauthorised_at_send", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    rig.watch(watcher, instance(std::string{kFanModel}, "k1"), "carol");
    auto const mid = rig.create(caller, "k1", "alice");

    CHECK(rig.execute(caller, mid, "T_FanTouch", R"({"by":1})", "alice").kind == "ok");
    rig.flush();
    REQUIRE(rig.wire(watcher).changes().size() == 1U);

    guard->denyInstances("carol");
    CHECK(rig.execute(caller, mid, "T_FanTouch", R"({"by":1})", "alice").kind == "ok");
    rig.flush();

    CHECK(rig.wire(watcher).changes().size() == 1U);
    CHECK(rig.wire(watcher).resyncs() == 1U);
    CHECK(rig.instanceWatchers(kFanModel, "k1").empty());
}

TEST_CASE("assign_promoted_instance_reaches_watcher", "[push][watch]") {
    FanRig rig;
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    rig.watch(watcher, instance(std::string{kFanModel}, "k9"));
    auto const mid = rig.create(caller);

    // Admitted while the instance is private...
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 9;
    env.modelId = mid;
    env.modelType = std::string{kFanModel};
    env.actionType = "T_FanGatedTouch";
    env.body = R"({"by":1})";
    auto waiter = std::make_shared<::morph::testing::WaitReply>();
    rig.server->handle(::morph::wire::encode(env), [waiter](std::string const& msg) { (*waiter)(msg); }, caller);
    // ...promoted to a key before it finishes...
    auto const assigned = ::morph::wire::decode(rig.server->handleInline(
        ::morph::wire::encode(::morph::wire::makeAssign(std::string{kFanModel}, "k9", mid)), caller));
    REQUIRE(assigned.kind == "ok");
    fanGate().release();
    REQUIRE(waiter->await());
    REQUIRE(waiter->env.kind == "ok");
    rig.flush();

    // ...so its change is matched against the key it holds now.
    auto const bodies = rig.wire(watcher).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().instances.size() == 1U);
    CHECK(bodies.front().instances.front().primary == "k9");
    CHECK(bodies.front().instances.front().instance == mid);
    CHECK(rig.wire(caller).snapshot().empty());
}

TEST_CASE("expired_session_drop_is_one_resync", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    rig.watch(watcher,
              {.records = {"T_FanRow"}, .instances = {{.modelType = std::string{kFanModel}, .primary = "k1"}}},
              "carol");
    auto const mid = rig.create(caller, "k1", "alice");

    guard->expire("carol");
    // A write that reaches both of carol's topics drops both, and owes one resync.
    CHECK(rig.execute(caller, mid, "T_FanEdit", R"({"id":1})", "alice").kind == "ok");
    CHECK(rig.execute(caller, mid, "T_FanTouch", R"({"by":1})", "alice").kind == "ok");
    rig.flush();

    CHECK(rig.wire(watcher).topics() == std::vector<std::string>{"resync"});
}

TEST_CASE("expired_session_drops_an_instance_only_watch", "[push][watch]") {
    auto const guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    rig.watch(watcher, instance(std::string{kFanModel}, "k1"), "carol");
    auto const mid = rig.create(caller, "k1", "alice");

    // The instance change is the first topic carol's watch is asked about: its session no longer
    // authenticates, so the watch goes and the connection is owed a resync instead of the change.
    guard->expire("carol");
    CHECK(rig.execute(caller, mid, "T_FanTouch", R"({"by":1})", "alice").kind == "ok");
    rig.flush();
    CHECK(rig.wire(watcher).topics() == std::vector<std::string>{"resync"});

    // The drop is permanent: a later change reaches no one.
    CHECK(rig.execute(caller, mid, "T_FanTouch", R"({"by":2})", "alice").kind == "ok");
    rig.flush();
    CHECK(rig.wire(watcher).topics() == std::vector<std::string>{"resync"});
}

TEST_CASE("principal_change_owes_one_resync", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, std::make_shared<SecretGuard>()};
    auto const cid = rig.connect();
    auto const idle = rig.connect();
    rig.watch(cid, records({"T_FanRow", "T_FanOther"}), "alice");
    rig.watch(idle, records({}), "alice");

    // A register under bob drops both of alice's watches at once.
    (void)rig.create(cid, {}, "bob");
    (void)rig.create(idle, {}, "bob");
    rig.flush();

    CHECK(rig.wire(cid).topics() == std::vector<std::string>{"resync"});
    // A connection that watched nothing has nothing to re-send.
    CHECK(rig.wire(idle).snapshot().empty());
}

TEST_CASE("client_drops_owe_no_resync", "[push][watch]") {
    FanRig rig;
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow", "T_FanOther"}));
    rig.watch(cid, records({"T_FanRow"}), {}, ::morph::wire::kUnwatchKind);
    rig.watch(cid, records({"T_FanRow"}, true));
    rig.flush();

    CHECK(rig.recordWatchers("T_FanOther").empty());
    CHECK(rig.wire(cid).snapshot().empty());
}

TEST_CASE("private_keys_stripped_between_unauthenticated_connections", "[push][watch]") {
    // No principal is verified on either connection: they are not the same
    // principal, so the other one is not given the keys, and the caller keeps
    // them only because it is the calling connection.
    FanRig rig;
    auto const caller = rig.connect();
    auto const other = rig.connect();
    rig.watch(caller, records({"T_FanPrivate"}));
    rig.watch(other, records({"T_FanPrivate"}));
    auto const mid = rig.create(caller);

    CHECK(rig.execute(caller, mid, "T_FanEditPrivate", R"({"id":4})").kind == "ok");
    rig.flush();

    auto const mine = rig.wire(caller).changes();
    REQUIRE(mine.size() == 1U);
    CHECK(keysOf(mine.front().records.front()) == std::vector<std::string>{"4"});
    auto const theirs = rig.wire(other).changes();
    REQUIRE(theirs.size() == 1U);
    REQUIRE(theirs.front().records.size() == 1U);
    CHECK_FALSE(theirs.front().records.front().keys.has_value());
}

TEST_CASE("private_keys_kept_for_the_calling_connection", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const bob = rig.connect();
    // No other alice connection: the caller keeps its keys, bob does not.
    rig.watch(caller, records({"T_FanPrivate"}), "alice");
    rig.watch(bob, records({"T_FanPrivate"}), "bob");
    auto const mid = rig.create(caller, {}, "alice");

    CHECK(rig.execute(caller, mid, "T_FanEditPrivate", R"({"id":7})", "alice").kind == "ok");
    rig.flush();

    auto const mine = rig.wire(caller).changes();
    REQUIRE(mine.size() == 1U);
    CHECK(keysOf(mine.front().records.front()) == std::vector<std::string>{"7"});
    auto const theirs = rig.wire(bob).changes();
    REQUIRE(theirs.size() == 1U);
    CHECK_FALSE(theirs.front().records.front().keys.has_value());
}

// Mutation: take the calling connection for the writer whoever watches on it (the next person signed in there is sent
// the keys of the one before).
TEST_CASE("private_keys_stripped_for_the_person_who_signed_in_on_the_callers_connection", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, std::make_shared<FlipGuard>()};
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanPrivate"}), "bob");
    // Alice's action, admitted before bob signed in, finishes now.
    rig.fanOut({::morph::effects::Changes{
                   .records = {{.record = "T_FanPrivate", .keys = std::vector{glz::raw_json{"4"}}}}, .instances = {}}},
               cid, "alice");
    rig.flush();
    auto const bodies = rig.wire(cid).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().records.size() == 1U);
    CHECK_FALSE(bodies.front().records.front().keys.has_value());
}

// Mutation: fan out only what the call reported as a success (the change is committed, and no screen hears of it).
TEST_CASE("a_change_the_journal_could_not_record_is_still_told", "[push][watch]") {
    class FullLog final : public ::morph::journal::IActionLog {
    public:
        void append(::morph::journal::LogEntry /*entry*/) override { throw std::runtime_error("journal is full"); }
        void flush() override {}
        [[nodiscard]] std::vector<::morph::journal::LogEntry> entries(std::string_view /*key*/) const override {
            return {};
        }
    };
    FanRig rig{std::chrono::milliseconds{0}, nullptr, std::chrono::milliseconds{0},
               [](::morph::backend::ServerConfig& config) {
                   config.logProvider = [](std::string_view, std::string_view) { return std::make_shared<FullLog>(); };
               }};
    auto const caller = rig.connect();
    auto const other = rig.connect();
    rig.watch(other, records({"T_FanRow"}));
    auto const made = ::morph::wire::decode(rig.server->handleInline(
        ::morph::wire::encode(::morph::wire::makeRegister(std::string{kFanModel}, "journalled")), caller));
    REQUIRE(made.kind == "ok");
    CHECK(rig.execute(caller, made.modelId, "T_FanEdit", R"({"id":5})").kind == "err");
    rig.flush();
    auto const bodies = rig.wire(other).changes();
    REQUIRE(bodies.size() == 1U);
    CHECK(bodies.front().records.front().record == "T_FanRow");
}

// ── Coalescing: one connection's changes merged into one event ───────────────

namespace {

using ::morph::backend::detail::ChangeCoalescer;

/// A change to `T_FanRow` naming @p keys, or the whole type when @p keys is empty.
::morph::effects::Changes rowChange(std::vector<std::string> const& keys) {
    ::morph::effects::RecordChange change{.record = "T_FanRow", .keys = std::nullopt};
    if (!keys.empty()) {
        change.keys.emplace();
        for (auto const& key : keys) {
            change.keys->emplace_back(key);
        }
    }
    return {.records = {std::move(change)}, .instances = {}};
}

/// @p count changes to `T_FanRow`, one key each, numbered from @p first.
std::vector<::morph::effects::Changes> rowBurst(std::size_t count, std::size_t first = 0) {
    std::vector<::morph::effects::Changes> burst;
    burst.reserve(count);
    for (std::size_t idx = 0; idx < count; ++idx) {
        burst.push_back(rowChange({std::to_string(first + idx)}));
    }
    return burst;
}

/// The keys "0" up to @p count - 1, as text.
std::vector<std::string> numbered(std::size_t count) {
    std::vector<std::string> keys;
    keys.reserve(count);
    for (std::size_t idx = 0; idx < count; ++idx) {
        keys.push_back(std::to_string(idx));
    }
    return keys;
}

constexpr auto kForever = std::chrono::hours{1};

}  // namespace

TEST_CASE("burst_of_100_is_one_event", "[push][watch]") {
    // The default window, as a deployment runs it.
    FanRig rig{std::chrono::milliseconds{0}, nullptr, ::morph::backend::ServerConfig{}.coalesceWindow};
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}));

    rig.fanOut(rowBurst(100), cid);
    REQUIRE(::morph::testing::waitUntil([&] { return !rig.wire(cid).snapshot().empty(); }));
    rig.flush();

    auto const bodies = rig.wire(cid).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().records.size() == 1U);
    CHECK(keysOf(bodies.front().records.front()) == numbered(100));
}

#ifdef __linux__
namespace {

/// While it lives, the process can open no descriptor. A timer's loop takes descriptors, and the open ones stay.
struct NoDescriptors {
    NoDescriptors() {
        REQUIRE(::getrlimit(RLIMIT_NOFILE, &before) == 0);
        rlimit none = before;
        none.rlim_cur = 0;
        REQUIRE(::setrlimit(RLIMIT_NOFILE, &none) == 0);
    }
    ~NoDescriptors() { restore(); }
    NoDescriptors(NoDescriptors const&) = delete;
    NoDescriptors& operator=(NoDescriptors const&) = delete;
    NoDescriptors(NoDescriptors&&) = delete;
    NoDescriptors& operator=(NoDescriptors&&) = delete;
    void restore() const { ::setrlimit(RLIMIT_NOFILE, &before); }
    rlimit before{};
};

}  // namespace

// Mutation: open the window before the timer is made (the change waits for a timer that does not exist).
TEST_CASE("a_change_is_sent_at_once_when_its_timer_cannot_be_made", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, nullptr, ::morph::backend::ServerConfig{}.coalesceWindow};
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}));
    {
        NoDescriptors const limited;
        rig.fanOut(rowBurst(1), cid);
        rig.flush();
        limited.restore();
        CHECK(rig.wire(cid).changes().size() == 1U);
    }
    // With descriptors again, changes are merged as before.
    rig.fanOut(rowBurst(100), cid);
    REQUIRE(::morph::testing::waitUntil([&] { return rig.wire(cid).changes().size() == 2U; }));
}
#endif

TEST_CASE("changes_absorbs_updates_keys", "[push][watch]") {
    ChangeCoalescer queue;
    queue.add(rowChange({"1", "2"}));
    queue.add(rowChange({}));
    queue.add(rowChange({"3"}));
    queue.add(::morph::effects::Changes{.records = {{.record = "T_FanOther", .keys = std::vector{glz::raw_json{"9"}}}},
                                        .instances = {}});
    CHECK(queue.keyCount() == 2U);

    auto const body = queue.take();
    REQUIRE(body.records.size() == 2U);
    CHECK(body.records[0].record == "T_FanRow");
    CHECK_FALSE(body.records[0].keys.has_value());
    CHECK(body.records[1].record == "T_FanOther");
    CHECK(keysOf(body.records[1]) == std::vector<std::string>{"9"});
    CHECK(queue.empty());
    CHECK(queue.keyCount() == 0U);
}

TEST_CASE("updates_keys_merge_once_each", "[push][watch]") {
    ChangeCoalescer queue;
    queue.add(rowChange({"1", "2"}));
    queue.add(rowChange({"2", "3"}));
    CHECK(queue.keyCount() == 3U);
    auto const body = queue.take();
    REQUIRE(body.records.size() == 1U);
    CHECK(keysOf(body.records.front()) == std::vector<std::string>{"1", "2", "3"});
}

// Mutation: drop a coalesced event over the envelope cap, as an oversized post is — the watcher never hears of
// either change.
TEST_CASE("coalesced_event_over_the_cap_goes_as_whole_types", "[push][watch]") {
    constexpr auto kWindow = std::chrono::milliseconds{20};
    FanRig rig{std::chrono::milliseconds{0}, nullptr, kWindow};
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}));
    // Two keys that each fit an envelope, and together do not.
    std::string const big = "\"" + std::string((::morph::wire::kMaxEnvelopeBytes / 2) + 16, 'k') + "\"";
    rig.fanOut({rowChange({big}), rowChange({big + " "})}, cid);
    REQUIRE(::morph::testing::waitUntil([&] { return !rig.wire(cid).snapshot().empty(); }));
    rig.flush();

    auto const bodies = rig.wire(cid).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().records.size() == 1U);
    CHECK(bodies.front().records.front().record == "T_FanRow");
    CHECK_FALSE(bodies.front().records.front().keys.has_value());
}

TEST_CASE("flush_at_256_keys_without_waiting", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, nullptr, kForever};
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}));

    rig.fanOut(rowBurst(::morph::backend::detail::kCoalesceKeyLimit - 1), cid);
    CHECK(rig.wire(cid).snapshot().empty());

    rig.fanOut(rowBurst(1, ::morph::backend::detail::kCoalesceKeyLimit - 1), cid);
    auto const bodies = rig.wire(cid).changes();
    REQUIRE(bodies.size() == 1U);
    CHECK(keysOf(bodies.front().records.front()) == numbered(::morph::backend::detail::kCoalesceKeyLimit));
}

TEST_CASE("burst_over_backlog_yields_one_resync", "[push][watch]") {
    constexpr auto kWindow = std::chrono::milliseconds{20};
    FanRig rig{std::chrono::milliseconds{0}, nullptr, kWindow};
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}));
    rig.wire(cid).backlog = ::morph::backend::kEventBacklogHigh + 1;

    // Past the key limit, so the queue is sent, and held back, at once.
    rig.fanOut(rowBurst(300), cid);
    CHECK(rig.wire(cid).snapshot().empty());

    rig.wire(cid).backlog = 0;
    rig.server->connectionDrained(cid);
    rig.server->connectionDrained(cid);
    // Past the window, so a queue left behind the hold-back would have been sent.
    std::this_thread::sleep_for(kWindow * 5);
    rig.flush();
    CHECK(rig.wire(cid).topics() == std::vector<std::string>{"resync"});
}

TEST_CASE("merged_keys_never_exceed_client_bound", "[push][watch]") {
    std::vector<std::string> many;
    many.reserve(::morph::effects::kMaxChangeKeys);
    for (std::size_t idx = 0; idx < ::morph::effects::kMaxChangeKeys; ++idx) {
        many.push_back(std::to_string(idx));
    }

    SECTION("one body at the bound stays keyed") {
        ChangeCoalescer queue;
        queue.add(rowChange(many));
        CHECK(queue.keyCount() == ::morph::effects::kMaxChangeKeys);
        auto const body = queue.take();
        REQUIRE(body.records.front().keys.has_value());
        CHECK(body.records.front().keys->size() == ::morph::effects::kMaxChangeKeys);
    }
    SECTION("a merge past the bound becomes whole-type") {
        ChangeCoalescer queue;
        queue.add(rowChange({"first"}));
        queue.add(rowChange(many));
        CHECK(queue.keyCount() == 1U);
        auto const body = queue.take();
        REQUIRE(body.records.size() == 1U);
        CHECK_FALSE(body.records.front().keys.has_value());

        // What the client's reader accepts.
        std::string payload;
        REQUIRE_FALSE(glz::write_json(body, payload));
        CHECK(::morph::wire::readChangesBody(payload).has_value());
    }
}

// A share several recipients hold merges into a queue as its topics would, and is left as it was. Mutation: count a
// held share's keys as zero -- the key limit is reached late.
TEST_CASE("a_queue_merges_a_held_share_as_it_merges_its_topics", "[push][watch]") {
    ::morph::effects::Changes topics = rowChange({"1", "2", "1"});
    topics.records.push_back({.record = "T_FanOther", .keys = std::nullopt});
    ::morph::effects::Changes const later = rowChange({"2", "3"});
    ::morph::effects::Changes const other{
        .records = {{.record = "T_FanOther", .keys = std::vector{glz::raw_json{"9"}}}}, .instances = {}};

    ChangeCoalescer merged;
    merged.add(topics);
    auto const shared = merged.share();
    CHECK(merged.empty());

    ChangeCoalescer viaShare;
    viaShare.add(shared);
    CHECK(viaShare.keyCount() == 3U);
    viaShare.add(later);
    viaShare.add(other);

    ChangeCoalescer direct;
    direct.add(topics);
    direct.add(later);
    direct.add(other);

    CHECK(viaShare.keyCount() == direct.keyCount());
    auto const viaBody = viaShare.take();
    auto const directBody = direct.take();
    REQUIRE(viaBody.records.size() == 2U);
    REQUIRE(directBody.records.size() == 2U);
    CHECK(keysOf(viaBody.records[0]) == std::vector<std::string>{"1", "2", "3"});
    CHECK(keysOf(viaBody.records[0]) == keysOf(directBody.records[0]));
    CHECK_FALSE(viaBody.records[1].keys.has_value());
    CHECK_FALSE(directBody.records[1].keys.has_value());

    REQUIRE(shared->body.records.size() == 2U);
    CHECK(keysOf(shared->body.records[0]) == std::vector<std::string>{"1", "2"});
}

TEST_CASE("instance_topics_deduplicated", "[push][watch]") {
    ChangeCoalescer queue;
    ::morph::effects::InstanceChange const keyed{.modelType = std::string{kFanModel}, .instance = 4, .primary = "k1"};
    ::morph::effects::InstanceChange const other{.modelType = std::string{kFanModel}, .instance = 5, .primary = {}};
    queue.add(::morph::effects::Changes{.records = {}, .instances = {keyed, other}});
    queue.add(::morph::effects::Changes{.records = {}, .instances = {keyed}});
    queue.add(::morph::wire::ChangesBody{
        .records = {}, .instances = {{.modelType = std::string{kFanModel}, .primary = "k1", .instance = 4}}});
    CHECK(queue.keyCount() == 2U);

    auto const body = queue.take();
    REQUIRE(body.instances.size() == 2U);
    CHECK(body.instances[0].primary == "k1");
    CHECK(body.instances[0].instance == 4U);
    CHECK(body.instances[1].instance == 5U);
}

TEST_CASE("closed_connection_drops_its_queue", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, nullptr, ::morph::backend::ServerConfig{}.coalesceWindow};
    auto const closing = rig.connect();
    auto const staying = rig.connect();
    rig.watch(closing, records({"T_FanRow"}));
    rig.watch(staying, records({"T_FanRow"}));

    std::latch done{1};
    rig.server->strand().post([&] {
        rig.server->fanOut(rowChange({"1"}), staying, {});
        rig.server->closeConnection(closing);
        done.count_down();
    });
    done.wait();

    // Both windows opened in the same task, the closed connection's first.
    REQUIRE(::morph::testing::waitUntil([&] { return !rig.wire(staying).snapshot().empty(); }));
    rig.flush();
    CHECK(rig.wire(closing).snapshot().empty());
    CHECK(rig.wire(staying).changes().size() == 1U);
}

TEST_CASE("resync_follows_queued_changes", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard, kForever};
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    rig.watch(watcher, records({"T_FanRow"}), "carol");

    rig.fanOut({rowChange({"1"})}, caller, "alice");
    CHECK(rig.wire(watcher).snapshot().empty());

    // This fan-out drops carol's watch: what was queued goes first, then the resync.
    guard->expire("carol");
    rig.fanOut({rowChange({"2"})}, caller, "alice");
    CHECK(rig.wire(watcher).topics() == std::vector<std::string>{"changes", "resync"});
    auto const bodies = rig.wire(watcher).changes();
    REQUIRE(bodies.size() == 1U);
    CHECK(keysOf(bodies.front().records.front()) == std::vector<std::string>{"1"});
}

TEST_CASE("resync_held_back_is_sent_once_on_drain", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard, ::morph::backend::ServerConfig{}.coalesceWindow};
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    rig.watch(watcher, records({"T_FanRow"}), "carol");
    rig.wire(watcher).backlog = ::morph::backend::kEventBacklogHigh + 1;

    guard->expire("carol");
    rig.fanOut({rowChange({"1"})}, caller, "alice");
    CHECK(rig.recordWatchers("T_FanRow").empty());
    CHECK(rig.wire(watcher).snapshot().empty());

    rig.wire(watcher).backlog = 0;
    rig.server->connectionDrained(watcher);
    rig.server->connectionDrained(watcher);
    rig.flush();
    CHECK(rig.wire(watcher).topics() == std::vector<std::string>{"resync"});
}

TEST_CASE("negative_coalesce_window_refused", "[push][watch]") {
    ::morph::exec::ThreadPoolExecutor pool{1};
    ::morph::backend::ServerConfig config;
    config.coalesceWindow = std::chrono::milliseconds{-1};
    CHECK_THROWS_AS(std::make_shared<RemoteServer>(pool, std::move(config)), std::invalid_argument);
}

TEST_CASE("principal_change_discards_queued_changes", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard, kForever};
    auto const caller = rig.connect();
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}), "carol");
    rig.fanOut({rowChange({"7777"})}, caller, "alice");

    // An envelope under dave: carol's queue is discarded, not sent, and one resync covers it.
    (void)rig.create(cid, {}, "dave");
    rig.flush();
    CHECK(rig.wire(cid).topics() == std::vector<std::string>{"resync"});

    // The next event dave is sent holds none of what was queued for carol.
    rig.watch(cid, records({"T_FanRow"}), "dave");
    rig.fanOut(rowBurst(::morph::backend::detail::kCoalesceKeyLimit, 1000), caller, "alice");
    auto const bodies = rig.wire(cid).changes();
    REQUIRE(bodies.size() == 1U);
    auto const keys = keysOf(bodies.front().records.front());
    CHECK(keys.size() == ::morph::backend::detail::kCoalesceKeyLimit);
    CHECK(std::ranges::find(keys, "7777") == keys.end());
}

// Mutation: leave a connection's window marked open after its event is sent -- the next change finds a window
// "open" that has no timer and is never sent.
TEST_CASE("a_second_burst_after_the_window_closed_is_sent_too", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, nullptr, std::chrono::milliseconds{20}};
    auto const caller = rig.connect();
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}));

    rig.fanOut({rowChange({"1"})}, caller);
    REQUIRE(::morph::testing::waitUntil([&] { return rig.wire(cid).changes().size() == 1U; }));
    rig.fanOut({rowChange({"2"})}, caller);
    REQUIRE(::morph::testing::waitUntil([&] { return rig.wire(cid).changes().size() == 2U; }));
    CHECK(keysOf(rig.wire(cid).changes().back().records.front()) == std::vector<std::string>{"2"});
}

// Recipients sent the same topics share one body and one encoded event; a recipient sent a record without its keys
// has a body of its own. Mutation: share bodies by the topics alone, not by whether their keys are sent -- bob and
// carol are sent alice's keys, or alice none.
TEST_CASE("shared_bodies_keep_each_recipients_keys", "[push][watch]") {
    auto guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard};
    auto const caller = rig.connect();
    auto const sameAlice = rig.connect();
    auto const bob = rig.connect();
    auto const carol = rig.connect();
    rig.watch(caller, records({"T_FanPrivate", "T_FanRow"}), "alice");
    rig.watch(sameAlice, records({"T_FanPrivate", "T_FanRow"}), "alice:other");
    rig.watch(bob, records({"T_FanPrivate", "T_FanRow"}), "bob");
    rig.watch(carol, records({"T_FanPrivate", "T_FanRow"}), "carol");

    ::morph::effects::Changes changes{.records = {{.record = "T_FanPrivate", .keys = std::vector{glz::raw_json{"4"}}},
                                                  {.record = "T_FanRow", .keys = std::vector{glz::raw_json{"6"}}}},
                                      .instances = {}};
    rig.fanOut({std::move(changes)}, caller, "alice");

    for (auto const cid : {caller, sameAlice, bob, carol}) {
        bool const writer = cid == caller || cid == sameAlice;
        INFO("connection " << cid << (writer ? " (alice)" : ""));
        auto const bodies = rig.wire(cid).changes();
        REQUIRE(bodies.size() == 1U);
        REQUIRE(bodies.front().records.size() == 2U);
        CHECK(bodies.front().records[0].record == "T_FanPrivate");
        if (writer) {
            CHECK(keysOf(bodies.front().records[0]) == std::vector<std::string>{"4"});
        } else {
            CHECK_FALSE(bodies.front().records[0].keys.has_value());
        }
        CHECK(bodies.front().records[1].record == "T_FanRow");
        CHECK(keysOf(bodies.front().records[1]) == std::vector<std::string>{"6"});
    }
}

// Two queues hold one fan-out's shared body; each then merges later changes into a copy of its own. Mutation: merge a
// later change into the shared body -- `first` is sent `T_FanOther`, which it never watched.
TEST_CASE("a_queue_holding_a_shared_body_merges_later_changes_into_its_own", "[push][watch]") {
    FanRig rig{std::chrono::milliseconds{0}, nullptr, std::chrono::milliseconds{20}};
    auto const caller = rig.connect();
    auto const first = rig.connect();
    auto const second = rig.connect();
    rig.watch(first, records({"T_FanRow"}));
    rig.watch(second, records({"T_FanRow", "T_FanOther"}));

    // One strand task, so all three land in the same windows.
    rig.fanOut({rowChange({"1"}),
                ::morph::effects::Changes{
                    .records = {{.record = "T_FanOther", .keys = std::vector{glz::raw_json{"9"}}}}, .instances = {}},
                rowChange({"2"})},
               caller);
    REQUIRE(::morph::testing::waitUntil(
        [&] { return rig.wire(first).changes().size() == 1U && rig.wire(second).changes().size() == 1U; }));
    rig.flush();

    auto const firstBodies = rig.wire(first).changes();
    REQUIRE(firstBodies.size() == 1U);
    REQUIRE(firstBodies.front().records.size() == 1U);
    CHECK(keysOf(firstBodies.front().records.front()) == std::vector<std::string>{"1", "2"});

    auto const secondBodies = rig.wire(second).changes();
    REQUIRE(secondBodies.size() == 1U);
    REQUIRE(secondBodies.front().records.size() == 2U);
    CHECK(secondBodies.front().records[0].record == "T_FanRow");
    CHECK(keysOf(secondBodies.front().records[0]) == std::vector<std::string>{"1", "2"});
    CHECK(secondBodies.front().records[1].record == "T_FanOther");
    CHECK(keysOf(secondBodies.front().records[1]) == std::vector<std::string>{"9"});
}

// Mutation: leave the window marked open when a queue is discarded -- changes queued afterwards never get a window.
TEST_CASE("changes_after_a_discarded_queue_are_sent", "[push][watch]") {
    auto const guard = std::make_shared<FlipGuard>();
    FanRig rig{std::chrono::milliseconds{0}, guard, std::chrono::milliseconds{300}};
    auto const caller = rig.connect();
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_FanRow"}), "carol");
    rig.fanOut({rowChange({"7777"})}, caller, "alice");

    (void)rig.create(cid, {}, "dave");
    rig.watch(cid, records({"T_FanRow"}), "dave");
    rig.fanOut({rowChange({"1"})}, caller, "alice");

    REQUIRE(::morph::testing::waitUntil(
        [&] {
            auto const bodies = rig.wire(cid).changes();
            return std::ranges::any_of(bodies, [](auto const& body) {
                return !body.records.empty() && keysOf(body.records.front()) == std::vector<std::string>{"1"};
            });
        },
        ::morph::testing::WaitBudget{std::chrono::milliseconds{5000}}));
}

// ── Time-derived facts: a record that changes by the clock alone ─────────────

namespace {

using std::chrono::milliseconds;

/// A server whose clock the test sets and whose recheck is short, so the clock is read soon after it moves.
struct TimedRig : FanRig {
    TimedRig()
        : FanRig{milliseconds{0}, nullptr, milliseconds{0}, [](::morph::backend::ServerConfig& config) {
                     config.clock = [] {
                         return ::morph::time::DateTime{
                             std::chrono::sys_time<milliseconds>{milliseconds{timedClockMs().load()}}};
                     };
                     config.clockRecheck = milliseconds{5};
                 }} {
        timedClockMs().store(1000);
        timedNextMs().store(0);
        timedAskHeld().store(false);
    }

    /// Whether @p cid is told, within a bound, that `T_TimedRow` changed as a whole type.
    bool toldOfRow(ConnectionId cid, std::size_t atLeast = 1) {
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (std::chrono::steady_clock::now() < deadline) {
            flush();
            if (wire(cid).changes().size() >= atLeast) {
                return true;
            }
            std::this_thread::sleep_for(milliseconds{2});
        }
        return false;
    }

    /// Whether @p cid is told nothing in a short while.
    bool toldNothing(ConnectionId cid) {
        std::this_thread::sleep_for(milliseconds{60});
        flush();
        return wire(cid).changes().empty();
    }
};

}  // namespace

TEST_CASE("a_watcher_is_told_when_the_clock_passes_a_reported_instant", "[push][watch][time]") {
    TimedRig rig;
    timedNextMs().store(5000);
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_TimedRow"}));
    // The first envelope handled, the watch above, asked for the instant.
    CHECK(rig.toldNothing(cid));

    timedClockMs().store(4999);
    CHECK(rig.toldNothing(cid));

    timedClockMs().store(5000);
    REQUIRE(rig.toldOfRow(cid));
    auto const bodies = rig.wire(cid).changes();
    REQUIRE(bodies.size() == 1U);
    REQUIRE(bodies.front().records.size() == 1U);
    CHECK(bodies.front().records.front().record == "T_TimedRow");
    CHECK_FALSE(bodies.front().records.front().keys.has_value());
}

TEST_CASE("an_instant_that_has_come_is_told_once", "[push][watch][time]") {
    TimedRig rig;
    timedNextMs().store(5000);
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_TimedRow"}));
    timedClockMs().store(5000);
    REQUIRE(rig.toldOfRow(cid));

    // The model still reports the instant that has come, as one whose clock runs ahead of the server's would: the
    // server asked again after firing, and does not tell the same instant twice.
    std::this_thread::sleep_for(milliseconds{60});
    rig.flush();
    CHECK(rig.wire(cid).changes().size() == 1U);
}

TEST_CASE("an_action_on_the_record_moves_the_awaited_instant", "[push][watch][time]") {
    TimedRig rig;
    timedNextMs().store(9000);
    auto const cid = rig.connect();
    auto const other = rig.connect();
    rig.watch(cid, records({"T_TimedRow"}));
    auto const timed = [&] {
        auto const env = ::morph::wire::makeRegister("T_TimedModel");
        auto const reply = ::morph::wire::decode(rig.server->handleInline(::morph::wire::encode(env), other));
        REQUIRE(reply.kind == "ok");
        return reply.modelId;
    }();
    auto const run = [&](std::int64_t atMs) {
        ::morph::wire::Envelope env;
        env.kind = "execute";
        env.callId = 3;
        env.modelId = timed;
        env.modelType = "T_TimedModel";
        env.actionType = "T_TimedSet";
        env.body = glz::write_json(SetTimedExpiry{.atMs = atMs}).value_or(std::string{});
        auto const waiter = std::make_shared<::morph::testing::WaitReply>();
        rig.server->handle(::morph::wire::encode(env), [waiter](std::string const& msg) { (*waiter)(msg); }, other);
        REQUIRE(waiter->await());
        REQUIRE(waiter->env.kind == "ok");
    };

    run(2000);  // earlier than the instant the server was waiting for
    REQUIRE(rig.toldOfRow(cid, 1));
    std::size_t const afterAction = rig.wire(cid).changes().size();

    timedClockMs().store(2000);
    REQUIRE(rig.toldOfRow(cid, afterAction + 1));
}

// Mutation: forget the awaited instant when the model is asked again (an instant that comes during the ask is told to
// nobody, and the model names only the one after it).
TEST_CASE("an_instant_that_comes_while_the_model_is_asked_again_is_told", "[push][watch][time]") {
    TimedRig rig;
    timedNextMs().store(5000);
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_TimedRow"}));
    CHECK(rig.toldNothing(cid));

    auto const asked = timedAsks().load();
    timedAskHeld().store(true);
    rig.fanOut(
        {::morph::effects::Changes{.records = {{.record = "T_TimedRow", .keys = std::nullopt}}, .instances = {}}},
        cid);
    REQUIRE(::morph::testing::waitUntil([&] { return timedAsks().load() > asked; }));
    std::size_t const before = rig.wire(cid).changes().size();
    timedClockMs().store(5000);
    timedNextMs().store(9000);  // what is next after the instant that has just come
    std::this_thread::sleep_for(milliseconds{30});
    timedAskHeld().store(false);
    CHECK(rig.toldOfRow(cid, before + 1));
}

// Mutation: ignore every report at or before the last told instant (after the clock is set back, the true instant is
// told to nobody).
TEST_CASE("an_instant_is_told_again_when_the_clock_was_set_back_before_it", "[push][watch][time]") {
    TimedRig rig;
    timedNextMs().store(9000);
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_TimedRow"}));
    timedClockMs().store(9000);
    REQUIRE(rig.toldOfRow(cid));

    timedClockMs().store(1000);
    rig.fanOut(
        {::morph::effects::Changes{.records = {{.record = "T_TimedRow", .keys = std::nullopt}}, .instances = {}}},
        cid);
    std::this_thread::sleep_for(milliseconds{60});
    rig.flush();
    std::size_t const before = rig.wire(cid).changes().size();
    timedClockMs().store(9000);
    CHECK(rig.toldOfRow(cid, before + 1));
}

TEST_CASE("no_pending_instant_tells_nothing", "[push][watch][time]") {
    TimedRig rig;
    auto const cid = rig.connect();
    rig.watch(cid, records({"T_TimedRow"}));
    timedClockMs().store(1'000'000);
    CHECK(rig.toldNothing(cid));
}

TEST_CASE("a_non_positive_clock_recheck_is_refused", "[push][watch][time]") {
    ::morph::exec::ThreadPoolExecutor pool{1};
    ::morph::backend::ServerConfig config;
    config.clockRecheck = milliseconds{0};
    CHECK_THROWS_AS(std::make_shared<RemoteServer>(pool, std::move(config)), std::invalid_argument);
}

TEST_CASE("the_process_registry_lists_the_reporter", "[push][watch][time]") {
    auto const sources = ::morph::effects::changeTimesOf();
    auto const found =
        std::ranges::find(sources, std::string{"T_TimedNext"}, &::morph::effects::ChangeTimeSource::action);
    REQUIRE(found != sources.end());
    CHECK(found->model == "T_TimedModel");
    CHECK(found->records == std::vector<std::string>{"T_TimedRow"});
}

// The reporter declarations are process-wide; a server asks only those its own registry can run. One that asked the
// rest would leave a model-strand task reading a registry its owner is free to destroy once the reply is in.
TEST_CASE("a_server_asks_only_the_reporters_its_registry_holds", "[push][watch][time]") {
    std::mutex mutex;
    std::vector<std::string> asked;
    ::morph::log::ScopedLoggerOverride const guard{
        [&](::morph::log::LogLevel, std::string_view message) {
            if (message.contains("[timeFacts]")) {
                std::scoped_lock const lock{mutex};
                asked.emplace_back(message);
            }
        },
        ::morph::log::LogLevel::debug,
    };
    ::morph::model::detail::ModelRegistryFactory registry;
    ::morph::model::detail::ActionDispatcher dispatcher;
    {
        ::morph::exec::ThreadPoolExecutor pool{2};
        auto const server =
            std::make_shared<RemoteServer>(pool, ::morph::backend::ServerConfig{}, dispatcher, registry);
        auto const reply = ::morph::wire::decode(
            server->handleInline(::morph::wire::encode(::morph::wire::makeRegister("T_NotHere"))));
        CHECK(reply.kind == "err");
    }  // the pool joins here: anything the server posted has run
    std::scoped_lock const lock{mutex};
    CHECK(asked.empty());
}

// ── The host ends the server, then the pool ─────────────────────────────────

namespace {

/// A worker pool the test marks as ended, as a host destroying it would. A post made from a thread that is neither
/// the test's nor one of the pool's workers (the server's timer thread) stalls first, so a host that ends the pool
/// meanwhile does so while the post is in progress. A post that finishes after the end is counted: over a real pool,
/// it would have written to freed memory. It is still forwarded, so the server it holds can go.
class EndablePool : public ::morph::exec::IExecutor {
public:
    explicit EndablePool(milliseconds stall) : _stall{stall} {}

    void post(std::function<void()> task) override {
        if (!inWorker() && std::this_thread::get_id() != _test) {
            _foreignInProgress.fetch_add(1);
            _foreignPosts.fetch_add(1);
            std::this_thread::sleep_for(_stall);
            if (_ended.load()) {
                _postsAfterEnd.fetch_add(1);
            }
            forward(std::move(task));
            _foreignInProgress.fetch_sub(1);
            return;
        }
        forward(std::move(task));
    }

    [[nodiscard]] bool isSerial() const noexcept override { return false; }

    /// What a host destroying the pool would do; a post that finishes after this is counted.
    void end() { _ended.store(true); }
    [[nodiscard]] int foreignPosts() const { return _foreignPosts.load(); }
    [[nodiscard]] int foreignInProgress() const { return _foreignInProgress.load(); }
    [[nodiscard]] int postsAfterEnd() const { return _postsAfterEnd.load(); }
    /// Tasks forwarded to the workers that have not finished: zero is when a host's pool destructor would return.
    [[nodiscard]] int workerTasks() const { return _workerTasks.load(); }

private:
    static bool& inWorker() {
        thread_local bool value = false;
        return value;
    }

    void forward(std::function<void()> task) {
        _workerTasks.fetch_add(1);
        _workers.post([this, task = std::move(task)] {
            inWorker() = true;
            task();
            inWorker() = false;
            _workerTasks.fetch_sub(1);
        });
    }

    milliseconds _stall;
    std::thread::id _test{std::this_thread::get_id()};
    std::atomic<bool> _ended{false};
    std::atomic<int> _foreignPosts{0};
    std::atomic<int> _foreignInProgress{0};
    std::atomic<int> _postsAfterEnd{0};
    std::atomic<int> _workerTasks{0};
    // Last: destroyed first, so its workers are joined while the counters above still exist.
    ::morph::exec::ThreadPoolExecutor _workers{2};
};

/// Polls @p done for up to five seconds.
template <typename Done>
bool within5s(Done done) {
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(milliseconds{1});
    }
    return true;
}

}  // namespace

// Mutation: have the clock-recheck timer's callback lock the server before it posts, and leave
// `~RemoteServer` without ending its timers first.
TEST_CASE("a_host_that_drops_the_server_may_end_the_pool_at_once_while_its_timer_posts", "[push][watch][time]") {
    timedClockMs().store(1000);
    timedNextMs().store(1000 + 3'600'000);  // an instant an hour ahead: the server rechecks the clock until it goes
    EndablePool pool{milliseconds{300}};
    ::morph::backend::ServerConfig config;
    config.clock = [] {
        return ::morph::time::DateTime{std::chrono::sys_time<milliseconds>{milliseconds{timedClockMs().load()}}};
    };
    config.clockRecheck = milliseconds{5};
    auto server = std::make_shared<RemoteServer>(pool, std::move(config));
    std::weak_ptr<RemoteServer> const alive{server};
    // The first envelope handled asks the model for its instant.
    REQUIRE(
        ::morph::wire::decode(server->handleInline(::morph::wire::encode(::morph::wire::makeRegister("T_TimedModel"))))
            .kind == "ok");

    // A recheck fired, and its post to the pool is in progress.
    REQUIRE(within5s([&] { return pool.foreignPosts() > 0; }));
    server.reset();
    bool const goneWhenReset = alive.expired();
    int const inProgressWhenReset = pool.foreignInProgress();
    pool.end();

    REQUIRE(within5s([&] { return pool.foreignInProgress() == 0 && alive.expired(); }));
    CHECK(goneWhenReset);
    CHECK(inProgressWhenReset == 0);
    CHECK(pool.postsAfterEnd() == 0);
    timedNextMs().store(0);
}

// Mutation: have the execute-timeout callback hold the server (capture `complete`), and leave `~RemoteServer` without
// ending the execute-timeout scheduler first.
TEST_CASE("a_host_that_drops_the_server_may_end_the_pool_at_once_while_its_execute_timeout_posts",
          "[push][watch][limits]") {
    EndablePool pool{milliseconds{300}};
    ::morph::backend::ServerConfig config;
    config.limits.executeTimeout = milliseconds{20};
    auto server = std::make_shared<RemoteServer>(pool, std::move(config));
    std::weak_ptr<RemoteServer> const alive{server};
    auto const registered =
        ::morph::wire::decode(server->handleInline(::morph::wire::encode(::morph::wire::makeRegister("T_FanModel"))));
    REQUIRE(registered.kind == "ok");
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 9;
    env.modelId = registered.modelId;
    env.modelType = "T_FanModel";
    env.actionType = "T_FanGatedRead";
    env.body = R"({"by":1})";
    auto const replies = std::make_shared<std::atomic<int>>(0);
    server->handle(::morph::wire::encode(env), [replies](std::string const& /*msg*/) { replies->fetch_add(1); });

    // The action holds a worker; its timeout fired, and its post to the pool is in progress. The action declares no
    // effects, so once it ends nothing but its own run holds the server.
    REQUIRE(within5s([&] { return pool.foreignPosts() > 0; }));
    server.reset();
    fanGate().release();
    // The action has finished and the workers are idle: a host's pool destructor would return now.
    REQUIRE(within5s([&] { return pool.workerTasks() == 0; }));
    pool.end();

    REQUIRE(within5s([&] { return pool.foreignInProgress() == 0 && alive.expired(); }));
    CHECK(pool.postsAfterEnd() == 0);
    CHECK(replies->load() == 1);
}

namespace {

/// Executes the gated `T_FanGatedTouch` on a fresh `T_FanModel` instance of @p server, counting its replies in
/// @p replies. The action declares effects, so its end queues a fan-out that holds the server on the server strand.
void startGatedTouch(RemoteServer& server, std::shared_ptr<std::atomic<int>> const& replies) {
    auto const registered =
        ::morph::wire::decode(server.handleInline(::morph::wire::encode(::morph::wire::makeRegister("T_FanModel"))));
    REQUIRE(registered.kind == "ok");
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 9;
    env.modelId = registered.modelId;
    env.modelType = "T_FanModel";
    env.actionType = "T_FanGatedTouch";
    env.body = R"({"by":1})";
    server.handle(::morph::wire::encode(env), [replies](std::string const& /*msg*/) { replies->fetch_add(1); });
}

}  // namespace

// Mutation: have `stopTimers()` leave the execute-timeout scheduler running.
TEST_CASE("a_host_that_stops_the_timers_may_end_the_pool_at_once_while_an_execute_timeout_posts_ahead_of_a_fan_out",
          "[push][watch][limits]") {
    EndablePool pool{milliseconds{300}};
    ::morph::backend::ServerConfig config;
    config.limits.executeTimeout = milliseconds{20};
    auto server = std::make_shared<RemoteServer>(pool, std::move(config));
    std::weak_ptr<RemoteServer> const alive{server};
    auto const replies = std::make_shared<std::atomic<int>>(0);
    startGatedTouch(*server, replies);

    // The action holds a worker; its timeout fired, and its post to the pool is in progress. When the action ends, its
    // fan-out holds the server on the server strand, queued behind that post.
    REQUIRE(within5s([&] { return pool.foreignPosts() > 0; }));
    server->stopTimers();
    server.reset();
    fanGate().release();
    // The action has finished and the workers are idle: a host's pool destructor would return now.
    REQUIRE(within5s([&] { return pool.workerTasks() == 0; }));
    pool.end();

    REQUIRE(within5s([&] { return pool.foreignInProgress() == 0 && alive.expired(); }));
    CHECK(pool.postsAfterEnd() == 0);
    CHECK(replies->load() == 1);
}

// Mutation: have `stopTimers()` leave the strand timer (drain deadlines, coalescing windows, clock rechecks) running.
TEST_CASE("a_host_that_stops_the_timers_may_end_the_pool_at_once_while_a_drain_deadline_posts_ahead_of_a_fan_out",
          "[push][watch][limits]") {
    // Where the drain's answer is delivered; outlives everything below.
    ::morph::exec::ThreadPoolExecutor answerPool{1};
    ::morph::exec::OwnerStrand answers{answerPool};
    EndablePool pool{milliseconds{300}};
    auto server = std::make_shared<RemoteServer>(pool, ::morph::backend::ServerConfig{});
    std::weak_ptr<RemoteServer> const alive{server};
    auto const replies = std::make_shared<std::atomic<int>>(0);
    startGatedTouch(*server, replies);
    auto const drained = server->drainedWithin(milliseconds{20}, answers);

    // The drain deadline fired while the action holds a worker, and its post to the pool is in progress.
    REQUIRE(within5s([&] { return pool.foreignPosts() > 0; }));
    server->stopTimers();
    server.reset();
    fanGate().release();
    REQUIRE(within5s([&] { return pool.workerTasks() == 0; }));
    pool.end();

    REQUIRE(within5s([&] { return pool.foreignInProgress() == 0 && alive.expired(); }));
    CHECK(pool.postsAfterEnd() == 0);
    CHECK(replies->load() == 1);
}

// Mutation: have `strandTimer()` leave a scheduler it makes after `stopTimers()` running, or have `stopTimers()` leave
// the execute-timeout scheduler running.
TEST_CASE("after_stop_timers_no_timer_fires_and_every_execute_still_answers", "[push][watch][limits]") {
    ::morph::exec::ThreadPoolExecutor pool{2};
    ::morph::backend::ServerConfig config;
    config.limits.executeTimeout = milliseconds{20};
    auto const server = std::make_shared<RemoteServer>(pool, std::move(config));
    // Before any drain deadline has made the strand timer, and twice: the second is a no-op.
    server->stopTimers();
    server->stopTimers();
    auto const registered =
        ::morph::wire::decode(server->handleInline(::morph::wire::encode(::morph::wire::makeRegister("T_FanModel"))));
    REQUIRE(registered.kind == "ok");
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 9;
    env.modelId = registered.modelId;
    env.modelType = "T_FanModel";
    env.actionType = "T_FanGatedTouch";
    env.body = R"({"by":1})";
    std::mutex mutex;
    std::vector<std::string> replies;
    server->handle(::morph::wire::encode(env), [&](std::string const& msg) {
        std::scoped_lock const lock{mutex};
        replies.push_back(::morph::wire::decode(msg).kind);
    });
    // Released well past both the execute timeout and the drain deadline, which would have answered first.
    std::jthread const release{[] {
        std::this_thread::sleep_for(milliseconds{200});
        fanGate().release();
    }};

    CHECK(morph::testing::awaitAnswer([&](auto& owner) { return server->drainedWithin(milliseconds{50}, owner); }));
    // The in-flight count drops just before the reply goes out, on another thread.
    REQUIRE(within5s([&] {
        std::scoped_lock const lock{mutex};
        return !replies.empty();
    }));
    std::scoped_lock const lock{mutex};
    CHECK(replies == std::vector<std::string>{"ok"});
}

// Mutation: write the watch reply with glz::write_json in `RemoteServer` (the reply does not read back).
TEST_CASE("a_refused_record_name_with_a_control_byte_reads_back_in_the_watch_reply",
          "[push][watch][control_byte_escaping]") {
    Rig const rig;
    auto const cid = rig.server->openConnection();
    std::string const name{"T_No\vSuchRow"};
    ::morph::wire::Envelope env;
    env.kind = std::string{::morph::wire::kWatchKind};
    env.callId = 7;
    env.session.token = "alice";
    env.body = ::morph::json::write(records({name})).value_or(std::string{});
    auto const reply = ::morph::wire::decode(rig.server->handleInline(::morph::wire::encode(env), cid));
    REQUIRE(reply.kind == "ok");
    auto const parsed = ::morph::wire::readWatchReply(reply.body);
    REQUIRE(parsed);
    CHECK(parsed->refusedRecords == std::vector<std::string>{name});
}

#ifdef __linux__
// Mutation: make the timer before the waiter is filed and let it throw (the completion never settles).
TEST_CASE("a_drain_whose_deadline_timer_cannot_be_made_is_told_so", "[push][watch][limits]") {
    ::morph::log::ScopedLoggerOverride const quiet{[](::morph::log::LogLevel, std::string_view) {}};
    FanRig rig;
    auto const replies = std::make_shared<std::atomic<int>>(0);
    startGatedTouch(*rig.server, replies);
    {
        NoDescriptors const limited;
        CHECK_THROWS(::morph::testing::awaitAnswer(
            [&](auto& owner) { return rig.server->drainedWithin(std::chrono::seconds{5}, owner); }));
    }
    fanGate().release();
    CHECK(::morph::testing::awaitAnswer(
        [&](auto& owner) { return rig.server->drainedWithin(std::chrono::seconds{5}, owner); }));
}
#endif
