// SPDX-License-Identifier: Apache-2.0
//
// What one remote execute allocates, as the server sees it: an encoded envelope handed to `RemoteServer::handle`, run
// on the model's strand and answered through the callback (the rig in bench/bench_remote_rig.hpp). And what fanning
// one change out to its watchers allocates, per watcher.
//
// Totals move by a few allocations between runs, because nothing pins the interleaving of the server's two pool
// threads, so they are reported rather than asserted. What is asserted is exact: each value below has a size no other
// allocation of the call comes near, so the allocations in that size's band are the copies of that value, whatever the
// threads do. Each is counted against decoding the message alone, which makes the copies a call cannot avoid.
//
// Its own binary: bench/bench_alloc_counter.hpp replaces the global allocation functions, which the unit-test binaries
// already replace for the OOM injector.

#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <glaze/glaze.hpp>
#include <latch>
#include <limits>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/connection_writer.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/records.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bench/bench_alloc_counter.hpp"
#include "bench/bench_remote_rig.hpp"

// An id of N characters, @p unit repeated: long enough to have a size band of its own.
template <std::size_t N>
struct AllocRemoteLongId {
    std::array<char, N> chars{};
    explicit constexpr AllocRemoteLongId(std::string_view unit) {
        for (std::size_t i = 0; i < N; ++i) {
            chars.at(i) = unit.at(i % unit.size());
        }
    }
    [[nodiscard]] constexpr std::string_view view() const { return {chars.data(), N}; }
};

inline constexpr AllocRemoteLongId<14000> kAllocRemoteModelId{"AllocRemoteMdl"};
inline constexpr AllocRemoteLongId<16000> kAllocRemoteRecordId{"AllocRemoteRow_"};
// External linkage, so glaze can mangle the reflected type names.
struct AllocRemotePing {
    int x = 0;
};
struct AllocRemotePong {
    int y = 0;
};
struct AllocRemoteRow {
    std::int64_t id{};
};
struct AllocRemoteRowList {
    std::vector<AllocRemoteRow> rows;
};
struct AllocRemoteEdit {
    std::int64_t id{};
};

// The record the fan-out cases change: a watched name is at most `wire::kMaxTopicNameBytes`, so its size band is
// its own among the fan-out's allocations rather than among the execute's.
inline constexpr AllocRemoteLongId<1000> kAllocFanRecordId{"AllocFanRow_"};
struct AllocFanRow {
    std::int64_t id{};
};
struct AllocFanRowList {
    std::vector<AllocFanRow> rows;
};
// Lists the record, so a connection may watch it.
struct AllocFanList {
    int limit{};
};

struct AllocRemoteModel {
    static AllocRemotePong execute(AllocRemotePing const& action) { return {.y = action.x * 2}; }
    static AllocRemoteRowList execute(AllocRemoteEdit const& action) { return {.rows = {{.id = action.id}}}; }
    static AllocFanRowList execute(AllocFanList const& /*action*/) { return {}; }
};

BRIDGE_REGISTER_RECORD(AllocRemoteRow, kAllocRemoteRecordId.view())
BRIDGE_REGISTER_RECORD(AllocFanRow, kAllocFanRecordId.view())
BRIDGE_REGISTER_MODEL(AllocRemoteModel, kAllocRemoteModelId.view())
BRIDGE_REGISTER_ACTION(AllocRemoteModel, AllocRemotePing, "AllocRemote_Ping")
BRIDGE_REGISTER_ACTION(AllocRemoteModel, AllocRemoteEdit, "AllocRemote_Edit")
BRIDGE_REGISTER_EFFECTS(AllocRemoteEdit, morph::effects::updates<AllocRemoteRow>)
BRIDGE_REGISTER_ACTION(AllocRemoteModel, AllocFanList, "AllocFan_List")

namespace {

constexpr int kWarmup = 50;
constexpr int kCalls = 200;

constexpr std::string_view kModelId = kAllocRemoteModelId.view();
constexpr std::string_view kRecordId = kAllocRemoteRecordId.view();
static_assert(kModelId.size() == 14000 && kRecordId.size() == 16000);

constexpr std::size_t kTokenSize = 20000;
constexpr std::size_t kPrincipalSize = 24000;
constexpr std::size_t kRequestIdSize = 28000;
constexpr std::size_t kMetadataValueSize = 32000;

::morph::session::Context sizedSession() {
    ::morph::session::Context session;
    session.principal = std::string(kPrincipalSize, 'p');
    session.token = std::string(kTokenSize, 't');
    session.requestId = std::string(kRequestIdSize, 'r');
    session.locale = "en-US";
    session.metadata = {{"feature", std::string(kMetadataValueSize, 'm')}};
    return session;
}

std::string executeMessage(std::string_view action, std::uint64_t instance, ::morph::session::Context session) {
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 9;
    env.modelId = instance;
    env.modelType = std::string{kModelId};
    env.actionType = std::string{action};
    env.body = action == "AllocRemote_Ping" ? R"({"x":1})" : R"({"id":1})";
    env.session = std::move(session);
    return ::morph::wire::encode(env);
}

// A string of n characters asks for n + 1 bytes, and a few more where the library rounds its capacity up.
morph::bench::AllocBand bandOf(std::size_t size) { return {.min = size + 1, .max = size + 64}; }

struct PerCall {
    double allocations = 0;
    double inBand = 0;
};

PerCall measure(morph::bench::RemoteRig& rig, std::string const& message, morph::bench::AllocBand band) {
    for (int i = 0; i < kWarmup; ++i) {
        rig.call(message);
    }
    rig.quiesce();
    morph::bench::startAllocCount(band);
    for (int i = 0; i < kCalls; ++i) {
        rig.call(message);
    }
    rig.quiesce();
    auto const counted = morph::bench::stopAllocCount();
    return {.allocations = static_cast<double>(counted.allocations) / kCalls,
            .inBand = static_cast<double>(counted.inBand) / kCalls};
}

// Allocations in @p band when the message is only decoded: the copies a call cannot avoid.
double decodeCopies(std::string const& message, morph::bench::AllocBand band) {
    morph::bench::startAllocCount(band);
    for (int i = 0; i < kCalls; ++i) {
        auto env = ::morph::wire::decode(message);
        static_cast<void>(env);
    }
    return static_cast<double>(morph::bench::stopAllocCount().inBand) / kCalls;
}

struct Field {
    std::string_view name;
    std::size_t size;
};

// Copies of the value of @p field per execute of @p action, and per decode alone.
std::pair<double, double> copiesOf(morph::bench::RemoteRig& rig, std::string_view action, Field field) {
    std::string const message = executeMessage(action, rig.instance(), sizedSession());
    auto const band = bandOf(field.size);
    double const decoded = decodeCopies(message, band);
    double const perCall = measure(rig, message, band).inBand;
    std::println("{:<17} {:<15} copies per call {:.2f} (decode alone {:.2f})", action, field.name, perCall, decoded);
    return {perCall, decoded};
}

}  // namespace

// The one copy past the decode is the session `IAuthorizer::admit` stamps the verified principal on for `authorize`.
TEST_CASE("remote execute allocations: an execute copies its session once past the decode", "[remote][allocations]") {
    morph::bench::RemoteRig rig{kModelId};
    for (std::string_view const action : {"AllocRemote_Ping", "AllocRemote_Edit"}) {
        for (Field const field :
             {Field{.name = "token", .size = kTokenSize}, Field{.name = "principal", .size = kPrincipalSize},
              Field{.name = "requestId", .size = kRequestIdSize},
              Field{.name = "metadata value", .size = kMetadataValueSize}}) {
            INFO(action << ": " << field.name);
            auto const [perCall, decoded] = copiesOf(rig, action, field);
            CHECK(perCall == decoded + 1.0);
        }
    }
}

// A call made through a `Bridge` shares the bridge's default session rather than copying it: a local execute, which
// never encodes it, copies no part of it. Mutation: copy the default session into each call.
TEST_CASE("local execute allocations: a call shares its bridge's default session instead of copying it",
          "[remote][allocations]") {
    ::morph::exec::ThreadPoolExecutor pool{2};
    ::morph::exec::MainThreadExecutor exec;
    ::morph::bridge::Bridge bridge{std::make_unique<::morph::backend::LocalBackend>(pool), exec};
    bridge.setDefaultSession(sizedSession());
    ::morph::bridge::BridgeHandler<AllocRemoteModel> handler{bridge, &exec};
    auto const run = [&](int calls) {
        int settled = 0;
        for (int i = 0; i < calls; ++i) {
            handler.execute(AllocRemotePing{.x = i})
                .then([&settled](AllocRemotePong const&) { ++settled; })
                .onError([](std::exception_ptr const&) {});
        }
        while (settled < calls) {
            exec.runFor(std::chrono::milliseconds{1});
        }
    };
    run(kWarmup);
    for (Field const field :
         {Field{.name = "token", .size = kTokenSize}, Field{.name = "principal", .size = kPrincipalSize},
          Field{.name = "requestId", .size = kRequestIdSize},
          Field{.name = "metadata value", .size = kMetadataValueSize}}) {
        INFO(field.name);
        morph::bench::startAllocCount(bandOf(field.size));
        run(kCalls);
        auto const counted = morph::bench::stopAllocCount();
        std::println("local execute     {:<15} copies per call {:.2f}", field.name,
                     static_cast<double>(counted.inBand) / kCalls);
        CHECK(counted.inBand == 0);
    }
}

// Mutation: build the `InstanceChange` before asking whether the action declared a `changesInstance` effect.
TEST_CASE("remote execute allocations: the model type is not copied to derive changes", "[remote][allocations]") {
    morph::bench::RemoteRig rig{kModelId};
    for (std::string_view const action : {"AllocRemote_Ping", "AllocRemote_Edit"}) {
        INFO(action);
        auto const [perCall, decoded] = copiesOf(rig, action, Field{.name = "model type", .size = kModelId.size()});
        CHECK(perCall == decoded);
    }
}

// The one copy is the record's name in the change reported for it. Mutation: copy the declared effects, or the
// records the result holds, out of the resolved registries.
TEST_CASE("remote execute allocations: an updates effect copies its record's name once, into the change",
          "[remote][allocations]") {
    morph::bench::RemoteRig rig{kModelId};
    auto const [perCall, decoded] =
        copiesOf(rig, "AllocRemote_Edit", Field{.name = "record", .size = kRecordId.size()});
    CHECK(decoded == 0.0);
    CHECK(perCall == 1.0);
    auto const pingCopies = copiesOf(rig, "AllocRemote_Ping", Field{.name = "record", .size = kRecordId.size()}).first;
    CHECK(pingCopies == 0.0);
}

TEST_CASE("remote execute allocations: totals per call", "[remote][allocations]") {
    morph::bench::RemoteRig rig{kModelId};
    for (bool const withSession : {false, true}) {
        for (std::string_view const action : {"AllocRemote_Ping", "AllocRemote_Edit"}) {
            std::string const message =
                executeMessage(action, rig.instance(), withSession ? sizedSession() : ::morph::session::Context{});
            PerCall const perCall = measure(rig, message, {});
            std::println("{:<17} session {:<6} {:.2f} allocations per call", action, withSession ? "sized" : "empty",
                         perCall.allocations);
        }
    }
}

// ── Fan-out: one change sent to W watchers ───────────────────────────────────
//
// A server whose connections negotiated events, W of which watch `kFanRecordId`; one more connection watches nothing.
// Changes to the record, each naming one key of `kFanKeySize` characters, are fanned out from one task on the server
// strand with no coalescing window, so each watcher's event is written inside that task. What is counted per change
// is compared between W = 1 and W = 8, so what the change costs once (building it, deriving nothing, encoding it)
// cancels, and what is left is the cost of each further watcher.

namespace {

constexpr std::string_view kFanRecordId = kAllocFanRecordId.view();
constexpr std::string_view kFanHelloKind = "alloc-fan-hello";
constexpr std::size_t kFanKeySize = 20000;
constexpr std::size_t kFanChanges = 100;
constexpr std::size_t kFanWarmup = 10;

// The key as raw JSON: a string of `kFanKeySize` characters, quotes included.
std::string const& fanKey() {
    static std::string const key = "\"" + std::string(kFanKeySize - 2, 'k') + "\"";
    return key;
}

// Negotiates events for the connection its hello arrives on, as the UI service's hello does.
class AllocFanHello final : public ::morph::backend::IEnvelopeService {
public:
    using IEnvelopeService::handle;

    [[nodiscard]] bool serves(std::string_view kind) const override { return kind == kFanHelloKind; }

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

class AllocFanRig {
public:
    explicit AllocFanRig(std::size_t watchers) {
        ::morph::backend::ServerConfig config;
        config.coalesceWindow = std::chrono::milliseconds{0};
        config.services.push_back(std::make_shared<AllocFanHello>());
        _server = std::make_shared<::morph::backend::RemoteServer>(_pool, std::move(config));
        for (std::size_t i = 0; i <= watchers; ++i) {
            auto const cid = _server->openConnection();
            _server->setConnectionWriter(
                cid,
                {.write = [this](std::string const& /*frame*/) { _events.fetch_add(1, std::memory_order_relaxed); },
                 .backlog = [] { return std::size_t{0}; }});
            ::morph::wire::Envelope hello;
            hello.kind = std::string{kFanHelloKind};
            hello.callId = 1;
            REQUIRE(::morph::wire::decode(_server->handleInline(::morph::wire::encode(hello), cid)).kind == "ok");
            if (i < watchers) {
                watch(cid);
            }
        }
    }

    // Fans @p count changes of the record out from one strand task.
    void run(std::size_t count) {
        std::latch done{1};
        _server->strand().post([&] {
            for (std::size_t i = 0; i < count; ++i) {
                ::morph::effects::Changes changes;
                std::vector<glz::raw_json> keys;
                keys.emplace_back(fanKey());
                changes.records.push_back({.record = std::string{kFanRecordId}, .keys = std::move(keys)});
                _server->fanOut(std::move(changes), 0, std::string_view{});
            }
            done.count_down();
        });
        done.wait();
    }

    [[nodiscard]] std::size_t events() const { return _events.load(std::memory_order_relaxed); }

private:
    void watch(::morph::backend::ConnectionId cid) {
        ::morph::wire::Envelope env;
        env.kind = std::string{::morph::wire::kWatchKind};
        env.callId = 2;
        env.body = glz::write_json(::morph::wire::WatchBody{.records = {std::string{kFanRecordId}}, .instances = {}})
                       .value_or(std::string{});
        auto const reply = ::morph::wire::decode(_server->handleInline(::morph::wire::encode(env), cid));
        REQUIRE(reply.kind == "ok");
        auto const parsed = ::morph::wire::readWatchReply(reply.body);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->refusedRecords.empty());
    }

    std::atomic<std::size_t> _events{0};
    ::morph::exec::ThreadPoolExecutor _pool{2};
    std::shared_ptr<::morph::backend::RemoteServer> _server;
};

// Allocations in @p band over `kFanChanges` changes fanned out to @p watchers watchers.
std::int64_t fanAllocations(std::size_t watchers, morph::bench::AllocBand band) {
    AllocFanRig rig{watchers};
    rig.run(kFanWarmup);
    auto const before = rig.events();
    morph::bench::startAllocCount(band);
    rig.run(kFanChanges);
    auto const counted = morph::bench::stopAllocCount();
    REQUIRE(rig.events() - before == watchers * kFanChanges);
    return static_cast<std::int64_t>(counted.inBand);
}

// Allocations in @p band per change for each watcher past the first.
std::int64_t perFurtherWatcher(std::string_view what, morph::bench::AllocBand band) {
    constexpr std::size_t kMany = 8;
    auto const one = fanAllocations(1, band);
    auto const many = fanAllocations(kMany, band);
    auto const changes = static_cast<double>(kFanChanges);
    std::println("fan-out {:<14} per change: W=1 {:.2f}, W={} {:.2f}", what, static_cast<double>(one) / changes, kMany,
                 static_cast<double>(many) / changes);
    auto const further = many - one;
    auto const step = static_cast<std::int64_t>((kMany - 1) * kFanChanges);
    // Exact division, or the remainder shows as a fraction that never equals a whole count.
    return further % step == 0 ? further / step : -1;
}

// Every allocation at least as large as the encoded event: its JSON body, the envelope, and their buffers.
morph::bench::AllocBand eventSized() {
    return {.min = kFanRecordId.size() + kFanKeySize, .max = std::numeric_limits<std::size_t>::max()};
}

}  // namespace

// Recipients sent the same topics share one merged body and one encoded event, so a further watcher costs no copy of
// the change and one event-sized allocation: the copy of the event its writer is handed, which takes it by value.
// Mutations: copy the change into each watcher's share of the fan-out (keys and name 1 each); merge it into each
// watcher's queue (2 each); encode each watcher's event (event-sized 3).
TEST_CASE("remote fan-out allocations: a change is merged and encoded once for every watcher sent it",
          "[remote][allocations]") {
    CHECK(perFurtherWatcher("key", bandOf(kFanKeySize)) == 0);
    CHECK(perFurtherWatcher("record name", bandOf(kFanRecordId.size())) == 0);
    CHECK(perFurtherWatcher("event-sized", eventSized()) == 1);
}
