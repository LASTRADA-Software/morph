// SPDX-License-Identifier: Apache-2.0
//
// Allocation census for one remote `execute` as the server sees it: an encoded envelope is handed to
// `RemoteServer::handle`, runs through the server strand and the model's strand, and the reply is written back through
// the callback. No socket and no client are involved, so what is counted is the server's work from the frame's
// payload on; the one copy of the message a transport makes to hand it over is made inside each counted call, as a
// transport's is.
//
// The request carries a session. An empty one allocates nothing for itself; a realistic one has a signed token past
// the small-string buffer, a principal, a request id and a locale of the sizes a deployment sends, and metadata. The
// difference between the two series is what the session costs a call, on a path that copies it into each call.
//
// Two actions are measured: one that declares no effect on any record, and one that does. The first shows what the
// server spends on effects bookkeeping for an action that changes nothing.
//
// Method, as in the local census (`bench_dispatch_allocations.cpp`): global `operator new` is replaced, counting is
// off until the warm-up is done, and every call is waited out before the next starts. The server runs on a two-thread
// pool, so allocations on its threads are counted along with the caller's. Nothing here pins the interleaving of those
// two threads the way the local census pins its worker, so the count is not exact: it moves by a few allocations over
// the whole window between runs, and the records carry a tolerance for it. A call's tail (the server strand's
// bookkeeping after the reply) is waited out before the counter stops.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON`, target `morph_bench_remote`.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <functional>
#include <glaze/glaze.hpp>
#include <latch>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/records.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <print>
#include <semaphore>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "bench/bench_alloc_counter.hpp"
#include "bench/bench_harness.hpp"

// External linkage, so glaze can mangle the reflected type names.
struct BenchRemotePing {
    int x = 0;
};
struct BenchRemotePong {
    int y = 0;
};

struct BenchRemoteRow {
    std::int64_t id{};
};
struct BenchRemoteRowList {
    std::vector<BenchRemoteRow> rows;
};
// Edits one row and returns it, declaring the change.
struct BenchRemoteEdit {
    std::int64_t id{};
};

struct BenchRemoteModel {
    BenchRemotePong execute(BenchRemotePing const& action) { return {.y = action.x * 2}; }
    BenchRemoteRowList execute(BenchRemoteEdit const& action) { return {.rows = {{.id = action.id}}}; }
};

BRIDGE_REGISTER_RECORD(BenchRemoteRow, "Bench_RemoteRow")
BRIDGE_REGISTER_MODEL(BenchRemoteModel, "Bench_RemoteModel")
BRIDGE_REGISTER_ACTION(BenchRemoteModel, BenchRemotePing, "Bench_RemotePing")
BRIDGE_REGISTER_ACTION(BenchRemoteModel, BenchRemoteEdit, "Bench_RemoteEdit")
BRIDGE_REGISTER_EFFECTS(BenchRemoteEdit, morph::effects::updates<BenchRemoteRow>)

namespace {

using ::morph::backend::RemoteServer;

constexpr int kWarmup = 100;
constexpr int kCalls = 500;
constexpr int kTimedRuns = 15;
constexpr int kTimedCalls = 100;

// Between runs the count moves by a few allocations in the whole window (under 0.2% of it), because nothing pins the
// interleaving of the two pool threads; one percent holds that and is far below the two-allocation differences worth
// seeing.
constexpr double kTolerance = 0.01;

// A session as a deployment sends one: a signed token a few hundred characters long, a principal and a request id past
// the small-string buffer, a locale and two metadata entries.
::morph::session::Context realisticSession() {
    ::morph::session::Context session;
    session.principal = "analyst.name@example.org";
    session.token = std::string(120, 'a') + "." + std::string(43, 'b');
    session.requestId = "0f8fad5b-d9cb-469f-a165-70867728950e";
    session.locale = "en-US";
    session.metadata = {{"feature.new-table", "on"}, {"experiment.bucket", "b7"}};
    return session;
}

std::string executeMessage(std::string_view action, std::uint64_t instance, ::morph::session::Context session) {
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 9;
    env.modelId = instance;
    env.modelType = "Bench_RemoteModel";
    env.actionType = std::string{action};
    env.body = action == "Bench_RemotePing" ? R"({"x":1})" : R"({"id":1})";
    env.session = std::move(session);
    return ::morph::wire::encode(env);
}

class Rig {
public:
    Rig() : _server{std::make_shared<RemoteServer>(_pool)}, _cid{_server->openConnection()} {
        auto const reply = ::morph::wire::decode(
            _server->handleInline(::morph::wire::encode(::morph::wire::makeRegister("Bench_RemoteModel")), _cid));
        REQUIRE(reply.kind == "ok");
        _instance = reply.modelId;
    }

    [[nodiscard]] std::uint64_t instance() const { return _instance; }

    // One call, waited out. The message is copied here, as a transport copies its frame's payload to hand it over.
    // Returns whether it was answered `ok`; a failed call aborts the run rather than count a refusal as a call.
    void call(std::string const& message) {
        std::binary_semaphore answered{0};
        bool ok = false;
        _server->handle(
            std::string{message},
            [&answered, &ok](std::string const& reply) {
                ok = reply.find("\"kind\":\"ok\"") != std::string::npos;
                answered.release();
            },
            _cid);
        answered.acquire();
        if (!ok) {
            static_cast<void>(std::fputs("remote execute was refused\n", stderr));
            std::abort();
        }
    }

    // Waits until the server has finished what a reply leaves behind on its strands.
    void quiesce() {
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
        std::latch done{1};
        _server->strand().post([&done] { done.count_down(); });
        done.wait();
    }

private:
    ::morph::exec::ThreadPoolExecutor _pool{2};
    std::shared_ptr<RemoteServer> _server;
    ::morph::backend::ConnectionId _cid;
    std::uint64_t _instance = 0;
};

void measure(Rig& rig, std::string_view what, std::string_view action, ::morph::session::Context session,
             std::string_view sessionKind) {
    std::string const message = executeMessage(action, rig.instance(), std::move(session));
    for (int i = 0; i < kWarmup; ++i) {
        rig.call(message);
    }
    rig.quiesce();
    morph::bench::startAllocCount();
    for (int i = 0; i < kCalls; ++i) {
        rig.call(message);
    }
    rig.quiesce();
    auto const counted = morph::bench::stopAllocCount();

    auto samples = morph::bench::repeat({.warmup = 2, .runs = kTimedRuns}, [&] {
        for (int i = 0; i < kTimedCalls; ++i) {
            rig.call(message);
        }
    });
    for (auto& sample : samples) {
        sample = sample * 1000.0 / kTimedCalls;
    }

    morph::bench::Case bench{"remote", "remote execute round trip"};
    bench.param("action", what).param("session", sessionKind).param("calls", kCalls);
    bench.count("allocations", static_cast<double>(counted.allocations) / kCalls, "count", kTolerance);
    bench.size("requested bytes", static_cast<double>(counted.bytes) / kCalls, "bytes", kTolerance);
    bench.time("time per call", samples, "us");
    std::println("{:<12} session {:<7} {:.2f} allocations, {:.0f} bytes, {:.1f} us per call", what, sessionKind,
                 static_cast<double>(counted.allocations) / kCalls, static_cast<double>(counted.bytes) / kCalls,
                 morph::bench::summarize(samples).median);
}

}  // namespace

TEST_CASE("remote benchmark: allocations of one execute", "[.benchmark][remote]") {
    Rig rig;
    for (std::string_view const sessionKind : {"empty", "signed"}) {
        auto const session = sessionKind == "empty" ? ::morph::session::Context{} : realisticSession();
        measure(rig, "no effects", "Bench_RemotePing", session, sessionKind);
        measure(rig, "with effects", "Bench_RemoteEdit", session, sessionKind);
    }
}
