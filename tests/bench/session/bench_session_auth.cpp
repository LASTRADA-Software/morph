// SPDX-License-Identifier: Apache-2.0
//
// What verifying a session token costs a call: `SigningAuthorizer` against no authorizer.
//
// Two views of the same cost. "authorizer admit" calls `admit` on the authorizer directly, on this thread, which is
// the check the server makes for each execute: its allocations per call are exact, and its time is the cost of one
// verification (base64 decode, HMAC-SHA256 over the token and the claims' parse) with nothing else around it. "remote
// execute" sends the same envelope, token included, through `RemoteServer::handle` with allow-all authorization and
// with the signing authorizer, so executes per second show what that cost is against a whole call.
//
// The token is the one `TokenIssuer` signs for a principal with two roles, verified against a fixed clock so a run
// does not depend on the date. The token is the same on every call, as a connection's is.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON`, target `morph_bench_session_auth`.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/session/session_auth.hpp>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bench/bench_alloc_counter.hpp"
#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"
#include "bench/bench_remote_rig.hpp"

// External linkage, so glaze can mangle the reflected type names.
struct BenchAuthPing {
    int x = 0;
};
struct BenchAuthPong {
    int y = 0;
};
struct BenchAuthModel {
    BenchAuthPong execute(BenchAuthPing const& action) { return {.y = action.x * 2}; }
};

BRIDGE_REGISTER_MODEL(BenchAuthModel, "Bench_AuthModel")
BRIDGE_REGISTER_ACTION(BenchAuthModel, BenchAuthPing, "Bench_AuthPing")

namespace {

constexpr std::string_view kSecret = "benchmark-secret-with-enough-length-for-hmac";
constexpr std::int64_t kNowMs = 2'000;

constexpr int kWarmup = 100;
constexpr int kCountedCalls = 500;
constexpr int kTimedRuns = 15;
constexpr int kTimedCalls = 200;

std::string signedToken() {
    ::morph::session::TokenIssuer const issuer{std::string{kSecret}, ::morph::session::hmacSha256};
    return issuer.issue({.principal = "analyst.name@example.org",
                         .issuedAtMs = 1'000,
                         .expiresAtMs = 4'000'000'000'000,
                         .roles = {"editor", "analyst"}});
}

std::shared_ptr<::morph::session::SigningAuthorizer> signingAuthorizer() {
    return std::make_shared<::morph::session::SigningAuthorizer>(std::string{kSecret}, ::morph::session::hmacSha256,
                                                                 [] { return kNowMs; });
}

std::string executeMessage(std::uint64_t instance, std::string const& token) {
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.callId = 9;
    env.modelId = instance;
    env.modelType = "Bench_AuthModel";
    env.actionType = "Bench_AuthPing";
    env.body = R"({"x":1})";
    env.session.token = token;
    env.session.requestId = "0f8fad5b-d9cb-469f-a165-70867728950e";
    return ::morph::wire::encode(env);
}

}  // namespace

TEST_CASE("session benchmark: one token verification", "[.benchmark][session]") {
    auto const authorizer = signingAuthorizer();
    ::morph::session::Context session;
    session.token = signedToken();
    session.requestId = "0f8fad5b-d9cb-469f-a165-70867728950e";
    bool allowed = true;
    for (int i = 0; i < kWarmup; ++i) {
        allowed = allowed && authorizer->admit(session, "Bench_AuthModel", "Bench_AuthPing").allowed;
    }
    REQUIRE(allowed);

    morph::bench::startAllocCount();
    for (int i = 0; i < kCountedCalls; ++i) {
        allowed = allowed && authorizer->admit(session, "Bench_AuthModel", "Bench_AuthPing").allowed;
    }
    auto const counted = morph::bench::stopAllocCount();
    REQUIRE(allowed);

    auto samples = morph::bench::repeat({.warmup = 2, .runs = kTimedRuns}, [&] {
        for (int i = 0; i < kTimedCalls; ++i) {
            allowed = allowed && authorizer->admit(session, "Bench_AuthModel", "Bench_AuthPing").allowed;
        }
    });
    REQUIRE(allowed);
    for (auto& sample : samples) {
        sample = sample * 1000.0 / kTimedCalls;
    }

    morph::bench::Case bench{"session", "authorizer admit"};
    bench.param("token bytes", session.token.size()).param("calls", kCountedCalls);
    bench.count("allocations", static_cast<double>(counted.allocations) / kCountedCalls);
    bench.size("requested bytes", static_cast<double>(counted.bytes) / kCountedCalls);
    bench.time("time per admit", samples, "us");
    std::println("admit: {:.1f} allocations, {:.1f} us per call, {}-byte token",
                 static_cast<double>(counted.allocations) / kCountedCalls, morph::bench::summarize(samples).median,
                 session.token.size());
}

TEST_CASE("session benchmark: executes per second with and without a signing authorizer", "[.benchmark][session]") {
    std::string const token = signedToken();
    for (std::string_view const kind : {"none", "signing"}) {
        morph::bench::RemoteRig rig{"Bench_AuthModel", kind == "none" ? nullptr : signingAuthorizer()};
        std::string const message = executeMessage(rig.instance(), token);
        for (int i = 0; i < kWarmup; ++i) {
            rig.call(message);
        }
        rig.quiesce();
        morph::bench::startAllocCount();
        for (int i = 0; i < kCountedCalls; ++i) {
            rig.call(message);
        }
        rig.quiesce();
        auto const counted = morph::bench::stopAllocCount();

        auto samples = morph::bench::repeat({.warmup = 2, .runs = kTimedRuns}, [&] {
            for (int i = 0; i < kTimedCalls; ++i) {
                rig.call(message);
            }
        });
        // Milliseconds per batch of calls, as executes per second.
        for (auto& sample : samples) {
            sample = kTimedCalls * 1000.0 / sample;
        }

        morph::bench::Case bench{"session", "remote execute with a signed token"};
        bench.param("authorizer", kind).param("calls", kCountedCalls);
        bench.rate("executes per second", samples);
        bench.count("allocations", static_cast<double>(counted.allocations) / kCountedCalls, "count", 0.01);
        std::println("{:<8} {:.0f} executes per second, {:.2f} allocations per call", kind,
                     morph::bench::summarize(samples).median,
                     static_cast<double>(counted.allocations) / kCountedCalls);
    }
}

// The execute's tolerance is the spread measured between runs of one binary over 20 runs on the hardware (4% without
// an authorizer, 9.5% with) and 10 under Valgrind (2.3%): the two pool threads' wake-ups land in the region unevenly.
// Retired instructions per token verification, and per remote execute with and without the signing authorizer. The
// execute runs the server on its pool, so the meter is opened before the rig builds the pool and counts the pool's
// threads too; the calls are made one at a time and the region ends when the strands have finished what a reply
// leaves.
TEST_CASE("session benchmark: instructions per admit and per execute", "[.benchmark][session][instructions]") {
    constexpr int kCalls = 200;
    {
        auto const authorizer = signingAuthorizer();
        ::morph::session::Context session;
        session.token = signedToken();
        session.requestId = "0f8fad5b-d9cb-469f-a165-70867728950e";
        morph::bench::Case bench{"session", "authorizer admit"};
        bench.param("token bytes", session.token.size());
        morph::bench::recordInstructions(
            bench, "instructions per admit", kCalls, morph::bench::kDefaultInstructionTolerance, [&] {
                bool allowed = true;
                for (int i = 0; i < kCalls; ++i) {
                    allowed = allowed && authorizer->admit(session, "Bench_AuthModel", "Bench_AuthPing").allowed;
                }
                if (!allowed) {
                    std::abort();
                }
            });
    }
    std::string const token = signedToken();
    for (std::string_view const kind : {"none", "signing"}) {
        morph::bench::Case bench{"session", "remote execute with a signed token"};
        bench.param("authorizer", kind);
        struct State {
            std::unique_ptr<morph::bench::RemoteRig> rig;
            std::string message;
        };
        morph::bench::recordInstructions(
            bench, "instructions per execute", kCalls,
            kind == "none" ? morph::bench::InstructionTolerance{.perf = 0.1, .callgrind = 0.06}
                           : morph::bench::InstructionTolerance{.perf = 0.2, .callgrind = 0.06},
            [&] {
                State state;
                state.rig = std::make_unique<morph::bench::RemoteRig>("Bench_AuthModel",
                                                                      kind == "none" ? nullptr : signingAuthorizer());
                state.message = executeMessage(state.rig->instance(), token);
                state.rig->call(state.message);
                state.rig->quiesce();
                return state;
            },
            [](State& state) {
                for (int i = 0; i < kCalls; ++i) {
                    state.rig->call(state.message);
                }
                state.rig->quiesce();
            });
    }
}
