// SPDX-License-Identifier: Apache-2.0

// `Metric::executeRefused` and `Metric::executeWaitMs` on `RemoteServer`: each
// way admission refuses an execute is counted once under its own reason, and
// never as an `executeErrors`. See docs/spec/core/observability.md, "Refusals".

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <latch>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/observability.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "test_support.hpp"

// NOLINTBEGIN(misc-use-internal-linkage): registered types must have external linkage.
namespace refusal_metrics_test {

inline std::atomic<int>& slowStarted() {
    static std::atomic<int> started{0};
    return started;
}

/// `count` has no default in the schema sense: it is not listed as optional,
/// so `RequireDeclaredFields` requires it.
struct Count {
    int count = 0;
};
struct Slow {
    int ms = 0;
};

struct Counter {
    int total = 0;
    int execute(Count const& action) {
        total += action.count;
        return total;
    }
    int execute(Slow const& action) {
        slowStarted().fetch_add(1);
        std::this_thread::sleep_for(std::chrono::milliseconds{action.ms});
        return action.ms;
    }
};

/// A second registered model, whose action pair names a type other than `Counter`.
struct Poke {
    int by = 0;
};
struct Other {
    int execute(Poke const& action) { return action.by; }
};

}  // namespace refusal_metrics_test
// NOLINTEND(misc-use-internal-linkage)

BRIDGE_REGISTER_MODEL(refusal_metrics_test::Counter, "RM_Counter")
BRIDGE_REGISTER_ACTION(refusal_metrics_test::Counter, refusal_metrics_test::Count, "RM_Count")
BRIDGE_REGISTER_ACTION(refusal_metrics_test::Counter, refusal_metrics_test::Slow, "RM_Slow")
BRIDGE_REGISTER_MODEL(refusal_metrics_test::Other, "RM_Other")
BRIDGE_REGISTER_ACTION(refusal_metrics_test::Other, refusal_metrics_test::Poke, "RM_Poke")

#ifndef MORPH_OBSERVABILITY_DISABLED

namespace {

using morph::backend::RemoteServer;
using morph::testing::WaitReply;

/// What the metric sink saw: the `reason` of every refusal, and how many
/// `executeErrors` and `executeWaitMs` samples arrived.
struct Spy {
    std::mutex mtx;
    std::vector<std::string> reasons;
    int errors = 0;
    std::vector<double> waits;
    std::vector<std::string> waitTags;
    /// Every tag value a per-execute metric carried: one entry per series.
    std::set<std::string> series;

    void noteSeries(morph::observe::MetricEvent const& evt) {
        for (auto const& [key, value] : evt.tags) {
            series.insert(std::string{key} + "=" + std::string{value});
        }
    }

    void install() {
        morph::observe::setMetricSink([this](morph::observe::MetricEvent const& evt) {
            std::scoped_lock const lock{mtx};
            switch (evt.metric) {
                case morph::observe::Metric::executeRefused:
                    for (auto const& [key, value] : evt.tags) {
                        reasons.push_back(std::string{key} + "=" + std::string{value});
                    }
                    break;
                case morph::observe::Metric::executeErrors:
                    ++errors;
                    noteSeries(evt);
                    break;
                case morph::observe::Metric::executeWaitMs:
                    noteSeries(evt);
                    waits.push_back(evt.value);
                    for (auto const& [key, value] : evt.tags) {
                        waitTags.push_back(std::string{key} + "=" + std::string{value});
                    }
                    break;
                case morph::observe::Metric::executeLatencyMs:
                    noteSeries(evt);
                    break;
                case morph::observe::Metric::executeInFlight:
                case morph::observe::Metric::registerCount:
                case morph::observe::Metric::deregisterCount:
                case morph::observe::Metric::queueDepth:
                case morph::observe::Metric::reconnectAttempts:
                case morph::observe::Metric::reconnectOutcome:
                case morph::observe::Metric::queueOverflow:
                case morph::observe::Metric::eventOversize:
                case morph::observe::Metric::fanOutRecipients:
                // Every enumerator has its case above.
                default:
                    break;
            }
        });
    }

    std::vector<std::string> refusals() {
        std::scoped_lock const lock{mtx};
        return reasons;
    }

    int errorCount() {
        std::scoped_lock const lock{mtx};
        return errors;
    }
};

/// Which of its hooks the authorizer refuses or throws from. The tests set
/// these after registering, so only the execute meets them.
struct Gate final : morph::session::IAuthorizer {
    bool denyType = false;
    bool denyInstance = false;
    bool throwOnAuthorize = false;

    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        if (throwOnAuthorize) {
            throw std::runtime_error("authorizer failed");
        }
        return !denyType;
    }
    [[nodiscard]] bool authorizeInstance(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                         std::string_view /*actionType*/, std::uint64_t /*modelId*/,
                                         std::string_view /*ownerPrincipal*/) const override {
        return !denyInstance;
    }
};

std::uint64_t registerCounter(RemoteServer& server) {
    WaitReply reply;
    server.handle(morph::wire::encode(morph::wire::makeRegister("RM_Counter")), std::ref(reply));
    REQUIRE(reply.await());
    REQUIRE(reply.env.kind == "ok");
    return reply.env.modelId;
}

morph::wire::Envelope executeEnv(std::uint64_t modelId, std::string_view actionType, std::string body) {
    morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 7;
    env.modelId = modelId;
    env.modelType = "RM_Counter";
    env.actionType = std::string{actionType};
    env.body = std::move(body);
    return env;
}

/// Waits until every task already posted to the server strand has run, which
/// includes the admission of every envelope handed to `handle()` before it.
void flushServerStrand(RemoteServer& server) {
    std::latch done{1};
    server.strand().post([&done] { done.count_down(); });
    done.wait();
}

morph::wire::Envelope run(RemoteServer& server, morph::wire::Envelope const& env) {
    WaitReply reply;
    server.handle(morph::wire::encode(env), std::ref(reply));
    REQUIRE(reply.await());
    return reply.env;
}

}  // namespace

TEST_CASE("an execute refused after shutdown began is counted as shuttingDown", "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    server->beginShutdown();
    auto const reply = run(*server, executeEnv(mid, "RM_Count", R"({"count":1})"));

    REQUIRE(reply.kind == "err");
    CHECK(reply.message == "server shutting down");
    CHECK(spy.refusals() == std::vector<std::string>{"reason=shuttingDown"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("an execute refused at the in-flight cap is counted as busy", "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    refusal_metrics_test::slowStarted().store(0);
    morph::exec::ThreadPoolExecutor pool{4};
    morph::backend::ServerConfig config;
    config.limits.maxInFlightExecutes = 1;
    auto const server = std::make_shared<RemoteServer>(pool, config);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    WaitReply slow;
    server->handle(morph::wire::encode(executeEnv(mid, "RM_Slow", R"({"ms":150})")), std::ref(slow));
    REQUIRE(morph::testing::waitUntil([] { return refusal_metrics_test::slowStarted().load() >= 1; }));
    auto const refused = run(*server, executeEnv(mid, "RM_Count", R"({"count":1})"));
    REQUIRE(slow.await());

    REQUIRE(refused.kind == "err");
    CHECK(refused.message == "server busy");
    CHECK(slow.env.kind == "ok");
    CHECK(spy.refusals() == std::vector<std::string>{"reason=busy"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("an execute refused by the authorizer is counted as unauthorized", "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const gate = std::make_shared<Gate>();
    auto const server = std::make_shared<RemoteServer>(pool, gate);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    SECTION("by type") { gate->denyType = true; }
    SECTION("by instance") { gate->denyInstance = true; }
    auto const reply = run(*server, executeEnv(mid, "RM_Count", R"({"count":1})"));

    REQUIRE(reply.kind == "err");
    CHECK(reply.message == "unauthorized");
    CHECK(spy.refusals() == std::vector<std::string>{"reason=unauthorized"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("an execute on an unknown model is counted as modelNotFound", "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    auto const reply = run(*server, executeEnv(mid + 1, "RM_Count", R"({"count":1})"));

    REQUIRE(reply.kind == "err");
    CHECK(reply.message == "model not found");
    CHECK(spy.refusals() == std::vector<std::string>{"reason=modelNotFound"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("an execute missing a required field is counted as payloadIncomplete", "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::ServerConfig config;
    config.payloadCompleteness = morph::backend::PayloadCompleteness::RequireDeclaredFields;
    auto const server = std::make_shared<RemoteServer>(pool, config);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    auto const reply = run(*server, executeEnv(mid, "RM_Count", "{}"));

    REQUIRE(reply.kind == "err");
    CHECK(reply.message == "payload missing required field(s): count");
    CHECK(spy.refusals() == std::vector<std::string>{"reason=payloadIncomplete"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("an execute whose admission throws is counted once as admissionFailed", "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const gate = std::make_shared<Gate>();
    auto const server = std::make_shared<RemoteServer>(pool, gate);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    gate->throwOnAuthorize = true;
    auto const reply = run(*server, executeEnv(mid, "RM_Count", R"({"count":1})"));

    REQUIRE(reply.kind == "err");
    CHECK(spy.refusals() == std::vector<std::string>{"reason=admissionFailed"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("an executeWithOrigin call after shutdown began is refused, counted, and holds up no drain",
          "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    server->beginShutdown();
    // Long enough that an admitted call would still be running at the drain deadline.
    WaitReply reply;
    server->executeWithOrigin(executeEnv(mid, "RM_Slow", R"({"ms":1500})"),
                              morph::session::RunOrigin{.kind = "test", .text = {}}, std::ref(reply));
    bool const drained = morph::testing::awaitAnswer(
        [&](auto& owner) { return server->drainedWithin(std::chrono::milliseconds{200}, owner); });
    REQUIRE(reply.await());

    CHECK(drained);
    REQUIRE(reply.env.kind == "err");
    CHECK(reply.env.message == "server shutting down");
    CHECK(spy.refusals() == std::vector<std::string>{"reason=shuttingDown"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("a refusal whose reply throws is counted once, under the gate's reason",
          "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    // The first reply, the refusal, throws; the server then answers the
    // throw through the same callback, which this time takes the answer.
    auto const calls = std::make_shared<std::atomic<int>>(0);
    auto const answer = std::make_shared<WaitReply>();
    server->handle(morph::wire::encode(executeEnv(mid + 1, "RM_Count", R"({"count":1})")),
                   [calls, answer](std::string const& msg) {
                       if (calls->fetch_add(1) == 0) {
                           throw std::runtime_error("transport write failed");
                       }
                       (*answer)(msg);
                   });
    REQUIRE(answer->await());

    CHECK(calls->load() == 2);
    CHECK(spy.refusals() == std::vector<std::string>{"reason=modelNotFound"});
    CHECK(spy.errorCount() == 0);
}

TEST_CASE("executes naming types their instance does not have are refused and open no metric series",
          "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    constexpr int kCalls = 20;
    std::vector<morph::wire::Envelope> calls;
    for (int i = 0; i < kCalls; ++i) {
        auto env = executeEnv(mid, "RM_Count_" + std::to_string(i), R"({"count":1})");
        env.modelType = "RM_Claimed_" + std::to_string(i);
        calls.push_back(std::move(env));
    }
    // A pair that is registered, but for another model type than this instance's.
    auto other = executeEnv(mid, "RM_Poke", R"({"by":1})");
    other.modelType = "RM_Other";
    calls.push_back(other);
    // A registered model type with an action it does not have.
    calls.push_back(executeEnv(mid, "RM_Poke", R"({"by":1})"));

    for (auto const& env : calls) {
        auto const reply = run(*server, env);
        REQUIRE(reply.kind == "err");
        CHECK(reply.message == "unknown action: " + env.modelType + "/" + env.actionType);
    }
    // The instance still runs its own actions, under its registered types.
    CHECK(run(*server, executeEnv(mid, "RM_Count", R"({"count":1})")).kind == "ok");

    std::scoped_lock const lock{spy.mtx};
    CHECK(spy.reasons == std::vector<std::string>(calls.size(), "reason=unknownAction"));
    CHECK(spy.errors == 0);
    CHECK(spy.series == std::set<std::string>{"modelType=RM_Counter", "actionType=RM_Count"});
}

TEST_CASE("an admitted execute is not counted as refused, and a failing one only as an error",
          "[remote][observability][refusal]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    CHECK(run(*server, executeEnv(mid, "RM_Count", R"({"count":1})")).kind == "ok");
    // A body that does not decode fails on the model's strand, after admission.
    CHECK(run(*server, executeEnv(mid, "RM_Count", R"({"count":"x"})")).kind == "err");

    CHECK(spy.refusals().empty());
    CHECK(spy.errorCount() == 1);
}

TEST_CASE("executeWaitMs covers the time an execute queued behind the one before it",
          "[remote][observability][wait]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;
    spy.install();

    // Both are admitted at once; the second starts only when the first has run.
    WaitReply first;
    WaitReply second;
    auto const before = std::chrono::steady_clock::now();
    server->handle(morph::wire::encode(executeEnv(mid, "RM_Slow", R"({"ms":60})")), std::ref(first));
    server->handle(morph::wire::encode(executeEnv(mid, "RM_Count", R"({"count":1})")), std::ref(second));
    flushServerStrand(*server);
    // The first may start this long before the second is admitted, and runs its 60 ms from there.
    std::chrono::duration<double, std::milli> const admitted = std::chrono::steady_clock::now() - before;
    REQUIRE(first.await());
    REQUIRE(second.await());
    REQUIRE(second.env.kind == "ok");

    std::scoped_lock const lock{spy.mtx};
    REQUIRE(spy.waits.size() == 2U);
    // A lower bound only, so a loaded machine cannot fail it.
    CHECK(spy.waits[1] >= 60.0 - admitted.count());
    CHECK(spy.waitTags == std::vector<std::string>{"modelType=RM_Counter", "actionType=RM_Slow",
                                                   "modelType=RM_Counter", "actionType=RM_Count"});
}

TEST_CASE("an execute admitted with no metric sink emits no wait sample", "[remote][observability][wait]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::observe::setMetricSink(nullptr);
    refusal_metrics_test::slowStarted().store(0);
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<RemoteServer>(pool);
    auto const mid = registerCounter(*server);
    Spy spy;

    // The second call is admitted while the first runs and no sink is
    // installed; the sink appears before it starts.
    WaitReply first;
    WaitReply second;
    server->handle(morph::wire::encode(executeEnv(mid, "RM_Slow", R"({"ms":100})")), std::ref(first));
    REQUIRE(morph::testing::waitUntil([] { return refusal_metrics_test::slowStarted().load() >= 1; }));
    server->handle(morph::wire::encode(executeEnv(mid, "RM_Count", R"({"count":1})")), std::ref(second));
    flushServerStrand(*server);
    spy.install();
    REQUIRE(first.await());
    REQUIRE(second.await());
    REQUIRE(second.env.kind == "ok");

    std::scoped_lock const lock{spy.mtx};
    CHECK(spy.waits.empty());
}

#endif  // MORPH_OBSERVABILITY_DISABLED
