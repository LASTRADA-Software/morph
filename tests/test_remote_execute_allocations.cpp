// SPDX-License-Identifier: Apache-2.0
//
// What one remote execute allocates, as the server sees it: an encoded envelope handed to `RemoteServer::handle`, run
// on the model's strand and answered through the callback (the rig in bench/bench_remote_rig.hpp).
//
// Totals move by a few allocations between runs, because nothing pins the interleaving of the server's two pool
// threads, so they are reported rather than asserted. What is asserted is exact: each value below has a size no other
// allocation of the call comes near, so the allocations in that size's band are the copies of that value, whatever the
// threads do. Each is counted against decoding the message alone, which makes the copies a call cannot avoid.
//
// Its own binary: bench/bench_alloc_counter.hpp replaces the global allocation functions, which the unit-test binaries
// already replace for the OOM injector.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/core/bridge.hpp>
#include <morph/core/effects.hpp>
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

struct AllocRemoteModel {
    static AllocRemotePong execute(AllocRemotePing const& action) { return {.y = action.x * 2}; }
    static AllocRemoteRowList execute(AllocRemoteEdit const& action) { return {.rows = {{.id = action.id}}}; }
};

BRIDGE_REGISTER_RECORD(AllocRemoteRow, kAllocRemoteRecordId.view())
BRIDGE_REGISTER_MODEL(AllocRemoteModel, kAllocRemoteModelId.view())
BRIDGE_REGISTER_ACTION(AllocRemoteModel, AllocRemotePing, "AllocRemote_Ping")
BRIDGE_REGISTER_ACTION(AllocRemoteModel, AllocRemoteEdit, "AllocRemote_Edit")
BRIDGE_REGISTER_EFFECTS(AllocRemoteEdit, morph::effects::updates<AllocRemoteRow>)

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
