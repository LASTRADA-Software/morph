// SPDX-License-Identifier: Apache-2.0

// Reclaim actions (`BRIDGE_REGISTER_RECLAIM`): what a model runs, as an action whose effects are announced, when the
// server destroys one of its instances because its last reference went.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <cstdint>
#include <latch>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/connection_writer.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/records.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <typeindex>
#include <utility>
#include <vector>

#include "test_support.hpp"

// Glaze reflects member names through an external-linkage object, so these types cannot sit in an anonymous
// namespace.
namespace remote_reclaim_test {

/// One claim on a shared row: the row and who holds it.
struct ClaimRow {
    std::int64_t id{};
    std::string holder;
};

struct ClaimList {
    std::vector<ClaimRow> rows;
};

/// Claims row @p id for the caller.
struct TakeClaim {
    std::int64_t id{};
};

/// Releases what the instance claims; what the server runs on reclaim.
struct DropClaims {};

/// Lists the claims; only there so a connection can watch the record.
struct ListClaims {};

/// Holds the instance's action gate until the test releases `holdGate()`.
struct HoldClaim {};

/// What every instance of the claim models shares, as a database would hold it.
struct Store {
    std::mutex mtx;
    std::map<std::int64_t, std::string> claims;
    /// Each run of `DropClaims`, as `<principal>/<origin kind>`, and each hold's end, in order.
    std::vector<std::string> log;
    std::atomic<int> destroyed{0};
    std::atomic<int> failingDestroyed{0};

    void reset() {
        std::scoped_lock const lock{mtx};
        claims.clear();
        log.clear();
        destroyed = 0;
        failingDestroyed = 0;
    }
    std::vector<std::string> logged() {
        std::scoped_lock const lock{mtx};
        return log;
    }
    std::size_t claimCount() {
        std::scoped_lock const lock{mtx};
        return claims.size();
    }
};

inline Store& store() {
    static Store instance;
    return instance;
}

inline std::binary_semaphore& holdGate() {
    static std::binary_semaphore gate{0};
    return gate;
}

/// Claims rows under the caller's principal and releases them by action.
struct ClaimModel {
    std::vector<std::int64_t> mine;

    ClaimModel() = default;
    ClaimModel(ClaimModel const&) = delete;
    ClaimModel& operator=(ClaimModel const&) = delete;
    ClaimModel(ClaimModel&&) = delete;
    ClaimModel& operator=(ClaimModel&&) = delete;
    // NOLINTNEXTLINE(bugprone-exception-escape): store() is constructed by the rig before any model exists.
    ~ClaimModel() { store().destroyed.fetch_add(1); }

    ClaimList execute(TakeClaim const& action) {
        auto const* context = ::morph::session::current();
        std::scoped_lock const lock{store().mtx};
        store().claims[action.id] = context != nullptr ? context->principal : std::string{};
        mine.push_back(action.id);
        return {.rows = {{.id = action.id, .holder = store().claims[action.id]}}};
    }
    ClaimList execute(DropClaims const& /*action*/) {
        auto const* context = ::morph::session::current();
        auto const* origin = ::morph::session::currentOrigin();
        std::scoped_lock const lock{store().mtx};
        store().log.push_back((context != nullptr ? context->principal : std::string{"<none>"}) + "/" +
                              (origin != nullptr ? origin->kind : std::string{"<none>"}));
        for (auto const id : mine) {
            store().claims.erase(id);
        }
        mine.clear();
        return {};
    }
    ClaimList execute(ListClaims const& /*action*/) { return {}; }
    ClaimList execute(HoldClaim const& /*action*/) {
        (void)holdGate().try_acquire_for(std::chrono::seconds{10});
        std::scoped_lock const lock{store().mtx};
        store().log.emplace_back("held");
        return {};
    }
};

/// Fails to release on reclaim.
struct FailDrop {};

/// A model whose reclaim action throws.
struct FailingClaimModel {
    FailingClaimModel() = default;
    FailingClaimModel(FailingClaimModel const&) = delete;
    FailingClaimModel& operator=(FailingClaimModel const&) = delete;
    FailingClaimModel(FailingClaimModel&&) = delete;
    FailingClaimModel& operator=(FailingClaimModel&&) = delete;
    // NOLINTNEXTLINE(bugprone-exception-escape): store() is constructed by the rig before any model exists.
    ~FailingClaimModel() { store().failingDestroyed.fetch_add(1); }

    ClaimList execute(FailDrop const& /*action*/) {
        {
            std::scoped_lock const lock{store().mtx};
            store().log.emplace_back("fail-drop");
        }
        throw std::runtime_error("the release failed");
    }
};

}  // namespace remote_reclaim_test

using namespace remote_reclaim_test;

BRIDGE_REGISTER_RECORD(ClaimRow, "T_ReclaimClaim")
BRIDGE_REGISTER_MODEL(ClaimModel, "T_ReclaimModel")
BRIDGE_REGISTER_ACTION(ClaimModel, TakeClaim, "T_ReclaimTake")
BRIDGE_REGISTER_EFFECTS(TakeClaim, morph::effects::changes<ClaimRow>)
BRIDGE_REGISTER_ACTION(ClaimModel, DropClaims, "T_ReclaimDrop")
BRIDGE_REGISTER_EFFECTS(DropClaims, morph::effects::changes<ClaimRow>)
BRIDGE_REGISTER_RECLAIM(ClaimModel, DropClaims)
BRIDGE_REGISTER_ACTION(ClaimModel, ListClaims, "T_ReclaimList")
BRIDGE_REGISTER_ACTION(ClaimModel, HoldClaim, "T_ReclaimHold")
BRIDGE_REGISTER_MODEL(FailingClaimModel, "T_ReclaimFailingModel")
BRIDGE_REGISTER_ACTION(FailingClaimModel, FailDrop, "T_ReclaimFailDrop")
BRIDGE_REGISTER_EFFECTS(FailDrop, morph::effects::changes<ClaimRow>)
BRIDGE_REGISTER_RECLAIM(FailingClaimModel, FailDrop)

namespace {

using ::morph::backend::ConnectionId;
using ::morph::backend::RemoteServer;

constexpr std::string_view kModel = "T_ReclaimModel";
constexpr std::string_view kHello = "t-reclaim-hello";

/// Verifies a session by its token: the token is the principal.
struct TokenIsPrincipal final : ::morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(const ::morph::session::Context& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }
    [[nodiscard]] std::optional<std::string> authenticate(const ::morph::session::Context& ctx) const override {
        if (ctx.token.empty()) {
            return std::nullopt;
        }
        return ctx.token;
    }
};

/// Negotiates events for the connection a `t-reclaim-hello` arrives on.
class Hello final : public ::morph::backend::IEnvelopeService {
public:
    using IEnvelopeService::handle;

    [[nodiscard]] bool serves(std::string_view kind) const override { return kind == kHello; }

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

/// The `changes` events one connection was sent, by record name.
struct Wire {
    std::mutex mtx;
    std::vector<std::string> records;

    ::morph::backend::ConnectionWriter writer() {
        return {.write =
                    [this](std::string const& frame) {
                        auto const env = ::morph::wire::decode(frame);
                        ::morph::wire::EventBody event;
                        if (env.kind != ::morph::wire::kEventKind || glz::read_json(event, env.body) ||
                            event.topic != ::morph::wire::kChangesTopic) {
                            return;
                        }
                        auto const body = ::morph::wire::readChangesBody(event.payload.str);
                        if (!body) {
                            return;
                        }
                        std::scoped_lock const lock{mtx};
                        for (auto const& change : body->records) {
                            records.push_back(change.record);
                        }
                    },
                .backlog = [] { return std::size_t{0}; }};
    }

    std::size_t heard() {
        std::scoped_lock const lock{mtx};
        return records.size();
    }
};

struct Rig {
    ::morph::exec::ThreadPoolExecutor pool{2};
    std::shared_ptr<RemoteServer> server;
    std::map<ConnectionId, std::unique_ptr<Wire>> wires;

    Rig() {
        store().reset();
        ::morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<Hello>());
        server = std::make_shared<RemoteServer>(pool, std::make_shared<TokenIsPrincipal>(), std::move(config));
    }

    ConnectionId connect() {
        auto const cid = server->openConnection();
        auto& wire = wires[cid];
        wire = std::make_unique<Wire>();
        server->setConnectionWriter(cid, wire->writer());
        ::morph::wire::Envelope hello;
        hello.kind = std::string{kHello};
        hello.callId = 1;
        REQUIRE(::morph::wire::decode(server->handleInline(::morph::wire::encode(hello), cid)).kind == "ok");
        return cid;
    }

    Wire& wire(ConnectionId cid) { return *wires.at(cid); }

    void watchClaims(ConnectionId cid, std::string const& token) const {
        ::morph::wire::Envelope env;
        env.kind = std::string{::morph::wire::kWatchKind};
        env.callId = 2;
        env.session.token = token;
        env.body =
            glz::write_json(::morph::wire::WatchBody{.records = {"T_ReclaimClaim"}, .instances = {}, .replace = false})
                .value_or(std::string{});
        auto const reply = ::morph::wire::decode(server->handleInline(::morph::wire::encode(env), cid));
        REQUIRE(reply.kind == "ok");
        auto const parsed = ::morph::wire::readWatchReply(reply.body);
        REQUIRE(parsed);
        REQUIRE(parsed->refusedRecords.empty());
    }

    [[nodiscard]] std::uint64_t create(ConnectionId cid, std::string const& token, std::string_view model = kModel,
                                       std::string const& primary = {}) const {
        auto env = primary.empty() ? ::morph::wire::makeRegister(std::string{model})
                                   : ::morph::wire::makeRegisterShared(std::string{model}, primary);
        env.session.token = token;
        auto const reply = ::morph::wire::decode(server->handleInline(::morph::wire::encode(env), cid));
        REQUIRE(reply.kind == "ok");
        return reply.modelId;
    }

    /// Starts @p actionType on @p instance and returns the waiter for its reply.
    // The connection, the instance, the body and the token are each named at every call site of this rig.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters)
    [[nodiscard]] std::shared_ptr<::morph::testing::WaitReply> start(ConnectionId cid, std::uint64_t instance,
                                                                     std::string_view actionType, std::string body,
                                                                     std::string const& token,
                                                                     std::string_view model = kModel) const {
        ::morph::wire::Envelope env;
        env.kind = "execute";
        env.session.token = token;
        env.callId = 9;
        env.modelId = instance;
        env.modelType = std::string{model};
        env.actionType = std::string{actionType};
        env.body = std::move(body);
        auto waiter = std::make_shared<::morph::testing::WaitReply>();
        server->handle(::morph::wire::encode(env), [waiter](std::string const& msg) { (*waiter)(msg); }, cid);
        return waiter;
    }
    // NOLINTEND(bugprone-easily-swappable-parameters)

    [[nodiscard]] ::morph::wire::Envelope execute(ConnectionId cid, std::uint64_t instance,
                                                  std::string_view actionType, std::string body,
                                                  std::string const& token, std::string_view model = kModel) const {
        auto const waiter = start(cid, instance, actionType, std::move(body), token, model);
        REQUIRE(waiter->await());
        return waiter->env;
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the connection and the instance are named at each call.
    [[nodiscard]] ::morph::wire::Envelope deregister(ConnectionId cid, std::uint64_t instance,
                                                     std::string const& token) const {
        ::morph::wire::Envelope env;
        env.kind = "deregister";
        env.callId = 3;
        env.modelId = instance;
        env.session.token = token;
        return ::morph::wire::decode(server->handleInline(::morph::wire::encode(env), cid));
    }
};

}  // namespace

// Spec rules: the release that destroys an instance runs its model's reclaim action under the principal the instance
// was registered for, with the origin `reclaim`, and announces its declared effects to watchers.
// Fails without the reclaim: the close erases the instance and nothing runs, so bob hears nothing and the claim stays.
TEST_CASE("reclaim: closing the holder's connection runs the reclaim action and tells a watcher",
          "[remote][reclaim]") {
    Rig rig;
    auto const alice = rig.connect();
    auto const bob = rig.connect();
    rig.watchClaims(bob, "bob");
    auto const instance = rig.create(alice, "alice");
    REQUIRE(rig.execute(alice, instance, "T_ReclaimTake", R"({"id":7})", "alice").kind == "ok");
    REQUIRE(morph::testing::waitUntil([&] { return rig.wire(bob).heard() == 1; }));
    CHECK(store().claimCount() == 1);

    rig.server->closeConnection(alice);
    CHECK(morph::testing::waitUntil([&] { return rig.wire(bob).heard() == 2; }));
    CHECK(store().logged() == std::vector<std::string>{"alice/reclaim"});
    CHECK(store().claimCount() == 0);
    CHECK(morph::testing::waitUntil([&] { return store().destroyed.load() == 1; }));
    // The instance is gone from the directory at once: an execute against it is refused.
    CHECK(rig.execute(bob, instance, "T_ReclaimList", "{}", "bob").message == "model not found");
}

// Spec rule: a deregister that destroys the instance runs the reclaim action too, once.
TEST_CASE("reclaim: a deregister runs the reclaim action once", "[remote][reclaim]") {
    Rig rig;
    auto const alice = rig.connect();
    auto const bob = rig.connect();
    rig.watchClaims(bob, "bob");
    auto const instance = rig.create(alice, "alice");
    REQUIRE(rig.execute(alice, instance, "T_ReclaimTake", R"({"id":1})", "alice").kind == "ok");
    REQUIRE(morph::testing::waitUntil([&] { return rig.wire(bob).heard() == 1; }));

    REQUIRE(rig.deregister(alice, instance, "alice").kind == "ok");
    CHECK(morph::testing::waitUntil([&] { return rig.wire(bob).heard() == 2; }));
    // A second deregister and the close find nothing left to reclaim.
    REQUIRE(rig.deregister(alice, instance, "alice").kind == "ok");
    rig.server->closeConnection(alice);
    CHECK(morph::testing::waitUntil([&] { return store().destroyed.load() == 1; }));
    CHECK(store().logged() == std::vector<std::string>{"alice/reclaim"});
    CHECK(store().claimCount() == 0);
}

// State and operation: an action still in flight on the instance when it is reclaimed finishes first; the reclaim
// action runs behind it, through the instance's action gate.
TEST_CASE("reclaim: the reclaim action runs after the action in flight", "[remote][reclaim]") {
    Rig rig;
    auto const alice = rig.connect();
    auto const instance = rig.create(alice, "alice");
    auto const held = rig.start(alice, instance, "T_ReclaimHold", "{}", "alice");
    // The hold is admitted before the close, which is posted behind it on the server strand.
    std::latch admitted{1};
    rig.server->strand().post([&admitted] { admitted.count_down(); });
    admitted.wait();
    rig.server->closeConnection(alice);
    std::latch closed{1};
    rig.server->strand().post([&closed] { closed.count_down(); });
    closed.wait();
    CHECK(store().logged().empty());
    holdGate().release();
    CHECK(morph::testing::waitUntil([&] { return store().logged().size() == 2; }));
    CHECK(store().logged() == std::vector<std::string>{"held", "alice/reclaim"});
    CHECK(morph::testing::waitUntil([&] { return store().destroyed.load() == 1; }));
    static_cast<void>(held->await());
}

// State and operation: a shared instance runs its reclaim action only when its last attachment goes, with no owner.
TEST_CASE("reclaim: a shared instance is reclaimed only by its last release", "[remote][reclaim]") {
    Rig rig;
    auto const alice = rig.connect();
    auto const bob = rig.connect();
    auto const first = rig.create(alice, "alice", kModel, "k1");
    auto const second = rig.create(bob, "bob", kModel, "k1");
    REQUIRE(first == second);
    rig.server->closeConnection(alice);
    std::latch closed{1};
    rig.server->strand().post([&closed] { closed.count_down(); });
    closed.wait();
    CHECK(rig.execute(bob, second, "T_ReclaimList", "{}", "bob").kind == "ok");
    CHECK(store().logged().empty());
    rig.server->closeConnection(bob);
    CHECK(morph::testing::waitUntil([&] { return store().destroyed.load() == 1; }));
    CHECK(store().logged() == std::vector<std::string>{"/reclaim"});
}

// Failure halfway: a reclaim action that throws is logged, announces nothing, and the instance still goes.
TEST_CASE("reclaim: a reclaim action that fails still lets the instance go, and announces nothing",
          "[remote][reclaim]") {
    Rig rig;
    auto const alice = rig.connect();
    auto const bob = rig.connect();
    rig.watchClaims(bob, "bob");
    static_cast<void>(rig.create(alice, "alice", "T_ReclaimFailingModel"));
    rig.server->closeConnection(alice);
    CHECK(morph::testing::waitUntil([&] { return store().failingDestroyed.load() == 1; }));
    CHECK(store().logged() == std::vector<std::string>{"fail-drop"});
    // Anything the failed release had announced would be queued by now: the instance went after it.
    std::latch flushed{1};
    rig.server->strand().post([&flushed] { flushed.count_down(); });
    flushed.wait();
    CHECK(rig.wire(bob).heard() == 0);
}

// Spec rules and closed sets: a reclaim action that is no registered action, that declares no effects or only
// `none`, and a model with two reclaim actions are each refused on the first read; the same registration twice is
// one.
TEST_CASE("reclaim: a registration that cannot announce or is ambiguous is refused", "[remote][reclaim]") {
    using morph::effects::Kind;
    using morph::effects::ReclaimSource;
    using morph::effects::detail::DeclaredEffect;
    using morph::effects::detail::EffectsMap;
    using morph::model::detail::ActionResult;
    using morph::model::detail::ActionResultSlotMap;

    struct ModelA {};
    struct ModelB {};
    ActionResultSlotMap slots;
    for (std::string const id : {"A_Release", "A_Read", "A_None", "A_Other"}) {
        slots.emplace(id, ActionResult{.action = typeid(ModelA), .resultSlots = {}, .holders = {}});
    }
    EffectsMap declared;
    morph::effects::detail::addEffects(declared, "A_Release",
                                       {DeclaredEffect{.kind = Kind::ChangesInstance, .record = std::nullopt}});
    morph::effects::detail::addEffects(declared, "A_Other",
                                       {DeclaredEffect{.kind = Kind::ChangesInstance, .record = std::nullopt}});
    morph::effects::detail::addEffects(declared, "A_None",
                                       {DeclaredEffect{.kind = Kind::None, .record = std::nullopt}});

    auto const refused = [&](std::vector<ReclaimSource> const& reclaims) -> std::string {
        try {
            static_cast<void>(morph::effects::detail::resolveForTesting({}, slots, declared, {}, {}, {}, reclaims));
        } catch (morph::model::EffectsRegistrationError const& error) {
            return error.what();
        }
        return {};
    };
    ReclaimSource const good{.action = "A_Release", .model = "M_A", .type = typeid(ModelA)};

    std::vector<ReclaimSource> twice;
    morph::effects::detail::addReclaim(twice, good);
    morph::effects::detail::addReclaim(twice, good);
    CHECK(twice.size() == 1);
    auto const resolved = morph::effects::detail::resolveForTesting({}, slots, declared, {}, {}, {}, twice);
    REQUIRE(resolved.reclaimOf(typeid(ModelA)) != nullptr);
    CHECK(resolved.reclaimOf(typeid(ModelA))->action == "A_Release");
    CHECK(resolved.reclaimOf(typeid(ModelB)) == nullptr);

    CHECK_THAT(refused({{.action = "A_Missing", .model = "M_A", .type = typeid(ModelA)}}),
               Catch::Matchers::ContainsSubstring("`A_Missing` runs when a M_A is reclaimed, but is not a registered "
                                                  "action"));
    CHECK_THAT(refused({{.action = "A_Read", .model = "M_A", .type = typeid(ModelA)}}),
               Catch::Matchers::ContainsSubstring("`A_Read` runs when a M_A is reclaimed, so it must declare"));
    CHECK_THAT(refused({{.action = "A_None", .model = "M_A", .type = typeid(ModelA)}}),
               Catch::Matchers::ContainsSubstring("`A_None` runs when a M_A is reclaimed, so it must declare"));
    CHECK_THAT(refused({good, {.action = "A_Other", .model = "M_A", .type = typeid(ModelA)}}),
               Catch::Matchers::ContainsSubstring("model `M_A` registers two reclaim actions"));
    // Key scope: one reclaim action per model, so two models may name the same action.
    CHECK(refused({good, {.action = "A_Release", .model = "M_B", .type = typeid(ModelB)}}).empty());
}
