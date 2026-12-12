// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <memory>
#include <morph/core/executor.hpp>
#include <morph/core/io_loop.hpp>
#include <morph/offline/network_monitor.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "test_support.hpp"

using namespace std::chrono_literals;
using morph::testing::waitUntil;

// ── Skeleton tests ────────────────────────────────────────────────────────────

TEST_CASE("morph::offline::NetworkMonitor: starts online when probe succeeds", "[monitor]") {
    morph::offline::NetworkMonitor mon{[] { return true; }, [] {}, [] {},
                                       morph::offline::NetworkMonitor::Config{.probeInterval = 50ms}};
    std::this_thread::sleep_for(20ms);
    REQUIRE(mon.isOnline());
}

TEST_CASE("morph::offline::NetworkMonitor: starts offline when probe fails", "[monitor]") {
    morph::offline::NetworkMonitor mon{
        [] { return false; }, [] {}, [] {},
        morph::offline::NetworkMonitor::Config{.probeInterval = 50ms, .failureThreshold = 1}};
    REQUIRE(waitUntil([&] { return !mon.isOnline(); }));
}

TEST_CASE("morph::offline::NetworkMonitor: stop() is safe to call and joins cleanly", "[monitor]") {
    morph::offline::NetworkMonitor mon{[] { return true; }, [] {}, [] {},
                                       morph::offline::NetworkMonitor::Config{.probeInterval = 50ms}};
    REQUIRE_NOTHROW(mon.stop());
    REQUIRE_NOTHROW(mon.stop());
}

TEST_CASE("morph::offline::NetworkMonitor: destructor joins thread without explicit stop", "[monitor]") {
    REQUIRE_NOTHROW([] {
        morph::offline::NetworkMonitor mon{[] { return true; }, [] {}, [] {},
                                           morph::offline::NetworkMonitor::Config{.probeInterval = 50ms}};
    }());
}

// ── Offline transition ────────────────────────────────────────────────────────

TEST_CASE("morph::offline::NetworkMonitor: fires onOffline after failureThreshold consecutive failures",
          "[monitor][state]") {
    std::atomic<int> offlineCount{0};
    std::atomic<bool> probeResult{true};

    morph::offline::NetworkMonitor mon{
        [&] { return probeResult.load(); }, [&] { ++offlineCount; }, [] {},
        morph::offline::NetworkMonitor::Config{.probeInterval = 30ms, .failureThreshold = 3}};

    // Let one successful probe run first.
    std::this_thread::sleep_for(50ms);
    REQUIRE(offlineCount.load() == 0);

    // Switch probe to failing.
    probeResult.store(false);

    // Wait for the transition (up to 500ms).
    REQUIRE(waitUntil([&] { return offlineCount.load() == 1; }));
    REQUIRE_FALSE(mon.isOnline());
}

TEST_CASE("morph::offline::NetworkMonitor: onOffline fires exactly once per transition", "[monitor][state]") {
    std::atomic<int> offlineCount{0};
    std::atomic<bool> probeResult{false};

    morph::offline::NetworkMonitor mon{
        [&] { return probeResult.load(); }, [&] { ++offlineCount; }, [] {},
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 2}};

    // Wait for the first transition, then hold well past it.
    REQUIRE(waitUntil([&] { return offlineCount.load() >= 1; }));
    std::this_thread::sleep_for(150ms);

    // Exactly one transition regardless of probe count.
    REQUIRE(offlineCount.load() == 1);
}

TEST_CASE("morph::offline::NetworkMonitor: stays online below failureThreshold", "[monitor][state]") {
    std::atomic<int> callCount{0};

    // threshold=3; fail probes 2 and 3 only, succeed all others.
    morph::offline::NetworkMonitor mon{
        [&] {
            int cnt = ++callCount;  // increment and capture atomically in this thread
            return cnt != 2 && cnt != 3;
        },
        [] { FAIL("onOffline must not fire"); }, [] {},
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 3}};

    std::this_thread::sleep_for(200ms);
    REQUIRE(mon.isOnline());
}

// ── Online recovery ───────────────────────────────────────────────────────────

TEST_CASE("morph::offline::NetworkMonitor: fires onOnline after onlineThreshold successes when offline",
          "[monitor][state]") {
    std::atomic<int> onlineCount{0};
    std::atomic<bool> probeResult{false};

    morph::offline::NetworkMonitor mon{
        [&] { return probeResult.load(); }, [] {}, [&] { ++onlineCount; },
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 1, .onlineThreshold = 2}};

    // Wait to go offline.
    REQUIRE(waitUntil([&] { return !mon.isOnline(); }));
    REQUIRE(onlineCount.load() == 0);

    // Restore probe and wait for recovery.
    probeResult.store(true);
    REQUIRE(waitUntil([&] { return onlineCount.load() == 1; }));
    REQUIRE(mon.isOnline());
}

TEST_CASE("morph::offline::NetworkMonitor: onOnline fires exactly once per recovery", "[monitor][state]") {
    std::atomic<int> onlineCount{0};
    std::atomic<bool> probeResult{false};

    morph::offline::NetworkMonitor mon{
        [&] { return probeResult.load(); }, [] {}, [&] { ++onlineCount; },
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 1, .onlineThreshold = 1}};

    REQUIRE(waitUntil([&] { return !mon.isOnline(); }));
    probeResult.store(true);
    REQUIRE(waitUntil([&] { return onlineCount.load() >= 1; }));
    std::this_thread::sleep_for(150ms);

    REQUIRE(onlineCount.load() == 1);
}

TEST_CASE("morph::offline::NetworkMonitor: full cycle  -  online -> offline -> online fires both callbacks once each",
          "[monitor][state]") {
    std::atomic<int> offlineCount{0};
    std::atomic<int> onlineCount{0};
    std::atomic<bool> probeResult{true};

    morph::offline::NetworkMonitor mon{
        [&] { return probeResult.load(); }, [&] { ++offlineCount; }, [&] { ++onlineCount; },
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 1, .onlineThreshold = 1}};

    // Go offline. Wait until the callback fires before touching probeResult
    // again — avoids a race where we store(true) before the offlineCount
    // check and the monitor fires onOnline before we assert onlineCount==0.
    probeResult.store(false);
    REQUIRE(waitUntil([&] { return offlineCount.load() == 1; }));
    REQUIRE(onlineCount.load() == 0);

    // Recover.
    probeResult.store(true);
    REQUIRE(waitUntil([&] { return onlineCount.load() == 1; }));
    REQUIRE(offlineCount.load() == 1);
}

TEST_CASE("morph::offline::NetworkMonitor: recovery below onlineThreshold does not fire onOnline",
          "[monitor][state]") {
    // Symmetric to "stays online below failureThreshold".
    // With onlineThreshold=3, only 2 consecutive successes should not trigger onOnline.
    std::atomic<int> onlineCount{0};
    std::atomic<int> probeCallCount{0};

    morph::offline::NetworkMonitor mon{
        [&] {
            int cnt = ++probeCallCount;
            // Fail first probe (go offline), then succeed probes 2 and 3, then fail again.
            // Two consecutive successes < onlineThreshold=3, so onOnline must not fire.
            return cnt == 2 || cnt == 3;
        },
        [] {}, [&] { ++onlineCount; },
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 1, .onlineThreshold = 3}};

    // Wait long enough for probes 1–4 to all have run.
    std::this_thread::sleep_for(150ms);
    REQUIRE(onlineCount.load() == 0);
}

// ── Thread safety ─────────────────────────────────────────────────────────────

TEST_CASE("morph::offline::NetworkMonitor: callbacks do not run on caller thread", "[monitor][threading]") {
    const auto callerThreadId = std::this_thread::get_id();
    std::atomic<bool> ranOnDifferentThread{false};
    std::atomic<bool> probeResult{true};

    morph::offline::NetworkMonitor mon{
        [&] { return probeResult.load(); },
        [&] { ranOnDifferentThread.store(std::this_thread::get_id() != callerThreadId); }, [] {},
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 1}};

    probeResult.store(false);
    REQUIRE(waitUntil([&] { return ranOnDifferentThread.load(); }));
}

TEST_CASE("morph::offline::NetworkMonitor: isOnline safe to call from multiple threads concurrently",
          "[monitor][threading]") {
    morph::offline::NetworkMonitor mon{[] { return true; }, [] {}, [] {},
                                       morph::offline::NetworkMonitor::Config{.probeInterval = 10ms}};

    std::vector<std::thread> readers;
    readers.reserve(8);
    std::atomic<int> reads{0};
    for (int i = 0; i < 8; ++i) {
        readers.emplace_back([&] {
            for (int j = 0; j < 100; ++j) {
                (void)mon.isOnline();
                ++reads;
            }
        });
    }
    for (auto& thr : readers) {
        thr.join();
    }
    REQUIRE(reads.load() == 800);
}

// ── Edge cases ────────────────────────────────────────────────────────────────

TEST_CASE("morph::offline::NetworkMonitor: null probe function is treated as offline", "[monitor][edge]") {
    // A null probe is a misconfiguration but must not crash. The monitor must
    // eventually transition to offline (null probe returns false every cycle).
    std::atomic<int> offlineCount{0};
    morph::offline::NetworkMonitor mon{
        nullptr, [&] { ++offlineCount; }, [] {},
        morph::offline::NetworkMonitor::Config{.probeInterval = 20ms, .failureThreshold = 1}};
    // Wait for the null-probe path to fire and trigger the offline transition.
    REQUIRE(waitUntil([&] { return offlineCount.load() == 1; }));
    REQUIRE_FALSE(mon.isOnline());
}

// ── The owner rule: the probe, the callbacks and stop() all run on the loop ──

TEST_CASE("morph::offline::NetworkMonitor: stop() called off the loop runs its body on the loop", "[monitor][owner]") {
    morph::exec::IoLoop loop;
    morph::testing::OwnerProbeRecorder const recorder{loop.loop()};
    std::atomic<int> probes{0};
    morph::offline::NetworkMonitor mon{loop,
                                       [&] {
                                           ++probes;
                                           return true;
                                       },
                                       [] {}, [] {}, morph::offline::NetworkMonitor::Config{.probeInterval = 5ms}};
    REQUIRE(waitUntil([&] { return probes.load() >= 2; }));
    REQUIRE_FALSE(morph::exec::runningOn(static_cast<core::async::IExecutor const&>(loop.loop())));

    mon.stop();

    CHECK(recorder.count("NetworkMonitor::stop") == 1U);
    CHECK(recorder.allPosted("NetworkMonitor::stop"));
    CHECK(recorder.allPosted("NetworkMonitor::probe"));
    // Once stop() has returned no further probe runs.
    int const afterStop = probes.load();
    std::this_thread::sleep_for(30ms);
    CHECK(probes.load() == afterStop);
}

TEST_CASE("morph::offline::NetworkMonitor: callbacks run on the IoLoop it was given", "[monitor][owner]") {
    morph::exec::IoLoop loop;
    std::atomic<bool> offlineOnLoop{false};
    std::atomic<bool> fired{false};
    morph::offline::NetworkMonitor const mon{
        loop, [] { return false; },
        [&] {
            offlineOnLoop = morph::exec::runningOn(static_cast<core::async::IExecutor const&>(loop.loop()));
            fired = true;
        },
        [] {}, morph::offline::NetworkMonitor::Config{.probeInterval = 5ms, .failureThreshold = 1}};
    REQUIRE(waitUntil([&] { return fired.load(); }));
    CHECK(offlineOnLoop.load());
}

TEST_CASE("morph::offline::NetworkMonitor: destroyed from inside its own callback, it does not wait on itself",
          "[monitor][owner]") {
    morph::exec::IoLoop loop;
    std::atomic<bool> destroyed{false};
    std::unique_ptr<morph::offline::NetworkMonitor> mon;
    std::atomic<morph::offline::NetworkMonitor*> ready{nullptr};
    mon = std::make_unique<morph::offline::NetworkMonitor>(
        loop,
        [&] {
            if (ready.load() != nullptr && !destroyed.load()) {
                mon.reset();
                destroyed = true;
            }
            return true;
        },
        [] {}, [] {}, morph::offline::NetworkMonitor::Config{.probeInterval = 5ms});
    ready.store(mon.get());
    REQUIRE(waitUntil([&] { return destroyed.load(); }));
}

// ── A throwing callback neither escapes the loop nor stops probing ─────────────
//
// The probe is guarded; onOffline and onOnline are host code of the same kind,
// run from the same timer. Each case lets one of them throw on every call, on
// a loop the test drives itself, so anything that escapes comes out of
// runOnce() where the test can see it.

TEST_CASE("morph::offline::NetworkMonitor: a throwing onOffline or onOnline does not escape the loop or stop probing",
          "[monitor][exception]") {
    for (bool const throwFromOnline : {false, true}) {
        INFO((throwFromOnline ? "onOnline" : "onOffline") << " throws");
        morph::exec::IoLoop loop{morph::exec::IoLoopDriver::Caller};
        std::atomic<int> probes{0};
        std::atomic<int> offlineCalls{0};
        std::atomic<int> onlineCalls{0};
        // Alternates, so with both thresholds at 1 every probe is a transition.
        auto const probe = [&] { return ++probes % 2 == 0; };
        auto const onOffline = [&, throwFromOnline] {
            ++offlineCalls;
            if (!throwFromOnline) {
                throw std::runtime_error("offline handler boom");
            }
        };
        auto const onOnline = [&, throwFromOnline] {
            ++onlineCalls;
            if (throwFromOnline) {
                throw std::runtime_error("online handler boom");
            }
        };
        morph::offline::NetworkMonitor mon{
            loop, probe, onOffline, onOnline,
            morph::offline::NetworkMonitor::Config{.probeInterval = 1ms, .failureThreshold = 1, .onlineThreshold = 1}};
        std::string escaped = "nothing escaped";
        auto const deadline = std::chrono::steady_clock::now() + 2s;
        while (std::chrono::steady_clock::now() < deadline && (offlineCalls.load() < 3 || onlineCalls.load() < 3)) {
            try {
                if (loop.loop().runOnce(5ms).idle) {
                    std::this_thread::sleep_for(1ms);
                }
            } catch (std::exception const& error) {
                escaped = std::string{"runOnce threw: "} + error.what();
                break;
            }
        }
        CHECK(escaped == "nothing escaped");
        // Probing went on after the throws, through further transitions both ways.
        CHECK(offlineCalls.load() >= 3);
        CHECK(onlineCalls.load() >= 3);
        mon.stop();
    }
}
