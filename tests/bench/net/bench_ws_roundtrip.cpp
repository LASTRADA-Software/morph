// SPDX-License-Identifier: Apache-2.0
//
// The latency of one small request and its reply over a real WebSocket on the loopback interface: a `Bridge` over a
// `SocketBackend` calls an action that returns its argument, through a `SocketServer` in front of a `RemoteServer`,
// one call at a time. Each call's latency is a sample, so the distribution shows a stall as well as the typical call:
// a message that waits on the sender's coalescing of small writes or on the receiver's delayed acknowledgement adds
// tens of milliseconds to its call, which lands in the upper percentiles and the slowest call and not in the median.
//
// Wall times only, so nothing here gates.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON -DMORPH_BUILD_NET=ON`, target `morph_bench_ws_roundtrip`.

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/net/socket_backend.hpp>
#include <morph/net/socket_server.hpp>
#include <print>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"

// External linkage, so glaze can mangle the reflected type names.
struct BenchWsEcho {
    int value = 0;
};
struct BenchWsEchoModel {
    int execute(BenchWsEcho const& action) { return action.value; }
};

BRIDGE_REGISTER_MODEL(BenchWsEchoModel, "Bench_WsEchoModel")
BRIDGE_REGISTER_ACTION(BenchWsEchoModel, BenchWsEcho, "Bench_WsEcho")

TEST_CASE("ws round trip benchmark: one small message", "[.benchmark][ws]") {
    constexpr int kWarmup = 200;
    constexpr int kCalls = 2000;

    morph::exec::ThreadPoolExecutor serverPool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::net::SocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    std::string const url = "ws://127.0.0.1:" + std::to_string(static_cast<unsigned>(wsServer.port()));
    auto backend = std::make_unique<morph::net::SocketBackend>(url);
    REQUIRE(backend->waitForConnected());
    morph::exec::MainThreadExecutor owner;
    morph::bridge::Bridge bridge{std::move(backend), owner};
    morph::bridge::BridgeHandler<BenchWsEchoModel> handler{bridge, &owner};

    std::atomic<int> answered{-1};
    auto const call = [&](int value) {
        answered.store(-1);
        handler.execute(BenchWsEcho{value})
            .then([&](int result) { answered.store(result); })
            .onError([&](std::exception_ptr const&) { answered.store(-2); });
        while (answered.load() == -1) {
            if (!owner.runOnce()) {
                std::this_thread::yield();
            }
        }
        return answered.load() == value;
    };
    // The first call binds the handler to a server-side instance; it is not a sample.
    for (int i = 1; i <= kWarmup; ++i) {
        REQUIRE(call(i));
    }
    std::vector<double> micros;
    for (int i = 1; i <= kCalls; ++i) {
        auto const began = std::chrono::steady_clock::now();
        bool const ok = call(i);
        micros.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - began).count());
        REQUIRE(ok);
    }

    morph::bench::Case bench{"ws-roundtrip", "small message round trip"};
    bench.param("calls", kCalls).param("transport", "loopback websocket");
    bench.time("latency", micros, "us");
    auto const stats = morph::bench::summarize(micros);
    std::println("round trip over {} calls: median {:.0f} us, p90 {:.0f} us, slowest {:.0f} us", kCalls, stats.median,
                 stats.p90, stats.max);
}
