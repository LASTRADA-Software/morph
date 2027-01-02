// SPDX-License-Identifier: Apache-2.0
//
// What fanning one changed record out to the connections that watch it costs as the number of connections grows.
//
// A server holds C connections, every one of which negotiated events and watches a record. W of them watch the record
// that changes; the rest watch another one, so each connection has a watch table and a lookup of the changed record in
// it has to miss. A batch of changes is then handed to `RemoteServer::fanOut` from one task on the server strand,
// with no coalescing window, so each watcher's event is written before the next change is fanned out. The time is read
// inside that task, which leaves out the hop onto the strand and the execute that would have produced the change: what
// is left is the lookup of watchers, the building and writing of their events and nothing else.
//
// With W held fixed the cost of a change is the same at C = 10, 100 and 1,000 if the server finds a record's watchers
// without visiting every connection, and grows with C if it does not. W = 0 is a change nobody watches.
//
// The events delivered per change are W exactly. The allocations per change are counted over every thread of the
// process while the work runs on one strand task, so an idle pool thread now and then lands an allocation in the
// window: two runs of one build differ by about 0.5%, and the count carries a 2% tolerance. One more allocation per
// change is a step of 50% or more, so the tolerance still catches it. The time is a distribution over repeated
// batches.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON`, target `morph_bench_fanout`.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <glaze/glaze.hpp>
#include <latch>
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
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bench/bench_alloc_counter.hpp"
#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"

// External linkage, so glaze can mangle the reflected type names.
struct BenchFanRow {
    std::int64_t id{};
    std::string name;
};

struct BenchFanRowList {
    std::vector<BenchFanRow> rows;
};

struct BenchFanOther {
    std::int64_t id{};
};

struct BenchFanOtherList {
    std::vector<BenchFanOther> rows;
};

// Edits one row and returns it.
struct BenchFanEdit {
    std::int64_t id{};
};

// Lists the other record; it exists so a connection can watch it.
struct BenchFanListOthers {
    int limit{};
};

struct BenchFanModel {
    BenchFanRowList execute(BenchFanEdit const& action) { return {.rows = {{.id = action.id, .name = "edited"}}}; }
    BenchFanOtherList execute(BenchFanListOthers const& /*action*/) { return {}; }
};

BRIDGE_REGISTER_RECORD(BenchFanRow, "Bench_FanRow")
BRIDGE_REGISTER_RECORD(BenchFanOther, "Bench_FanOther")
BRIDGE_REGISTER_MODEL(BenchFanModel, "Bench_FanModel")
BRIDGE_REGISTER_ACTION(BenchFanModel, BenchFanEdit, "Bench_FanEdit")
BRIDGE_REGISTER_EFFECTS(BenchFanEdit, morph::effects::updates<BenchFanRow>)
BRIDGE_REGISTER_ACTION(BenchFanModel, BenchFanListOthers, "Bench_FanListOthers")

namespace {

using ::morph::backend::ConnectionId;
using ::morph::backend::RemoteServer;

constexpr std::string_view kHelloKind = "bench-fan-hello";
constexpr std::string_view kChanged = "Bench_FanRow";
constexpr std::string_view kOther = "Bench_FanOther";

constexpr std::size_t kChangesPerBatch = 200;
constexpr int kWarmupBatches = 3;
constexpr int kTimedBatches = 15;

// Negotiates events for the connection its hello arrives on, as the UI service's hello does.
class Hello final : public ::morph::backend::IEnvelopeService {
public:
    using IEnvelopeService::handle;

    [[nodiscard]] bool serves(std::string_view kind) const override { return kind == kHelloKind; }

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

// A server with @c connections connections, @c watchers of which watch the record the batches change.
class Rig {
public:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the sweep names them in this order at every call.
    Rig(std::size_t connections, std::size_t watchers) : _watchers{watchers} {
        ::morph::backend::ServerConfig config;
        config.coalesceWindow = std::chrono::milliseconds{0};
        config.services.push_back(std::make_shared<Hello>());
        _server = std::make_shared<RemoteServer>(_pool, std::move(config));
        for (std::size_t i = 0; i < connections; ++i) {
            auto const cid = _server->openConnection();
            _server->setConnectionWriter(
                cid,
                {.write = [this](std::string const& /*frame*/) { _events.fetch_add(1, std::memory_order_relaxed); },
                 .backlog = [] { return std::size_t{0}; }});
            ::morph::wire::Envelope hello;
            hello.kind = std::string{kHelloKind};
            hello.callId = 1;
            REQUIRE(::morph::wire::decode(_server->handleInline(::morph::wire::encode(hello), cid)).kind == "ok");
            watch(cid, i < watchers ? kChanged : kOther);
        }
    }

    // Fans @c kChangesPerBatch changes of the watched record out from one strand task.
    // @return Microseconds per change, read inside the task.
    double runBatch() {
        std::latch done{1};
        double micros = 0.0;
        _server->strand().post([&] {
            auto const began = std::chrono::steady_clock::now();
            for (std::size_t i = 0; i < kChangesPerBatch; ++i) {
                ::morph::effects::Changes changes;
                std::vector<glz::raw_json> keys;
                keys.emplace_back("1");
                changes.records.push_back({.record = std::string{kChanged}, .keys = std::move(keys)});
                _server->fanOut(std::move(changes), 0, std::string_view{});
            }
            micros = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - began).count() /
                     static_cast<double>(kChangesPerBatch);
            done.count_down();
        });
        done.wait();
        return micros;
    }

    [[nodiscard]] std::size_t events() const { return _events.load(std::memory_order_relaxed); }
    [[nodiscard]] std::size_t watchers() const { return _watchers; }

private:
    void watch(ConnectionId cid, std::string_view record) {
        ::morph::wire::Envelope env;
        env.kind = std::string{::morph::wire::kWatchKind};
        env.callId = 2;
        env.body = glz::write_json(::morph::wire::WatchBody{.records = {std::string{record}}, .instances = {}})
                       .value_or(std::string{});
        auto const reply = ::morph::wire::decode(_server->handleInline(::morph::wire::encode(env), cid));
        REQUIRE(reply.kind == "ok");
        auto const parsed = ::morph::wire::readWatchReply(reply.body);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->refusedRecords.empty());
    }

    std::size_t _watchers;
    std::atomic<std::size_t> _events{0};
    ::morph::exec::ThreadPoolExecutor _pool{2};
    std::shared_ptr<RemoteServer> _server;
};

}  // namespace

TEST_CASE("fan-out benchmark: one changed record, C connections, W watchers", "[.benchmark][fanout]") {
    for (std::size_t const watchers : {std::size_t{0}, std::size_t{5}}) {
        for (std::size_t const connections : {std::size_t{10}, std::size_t{100}, std::size_t{1000}}) {
            Rig rig{connections, watchers};
            for (int i = 0; i < kWarmupBatches; ++i) {
                static_cast<void>(rig.runBatch());
            }
            std::vector<double> samples;
            samples.reserve(kTimedBatches);
            for (int i = 0; i < kTimedBatches; ++i) {
                samples.push_back(rig.runBatch());
            }
            auto const eventsBefore = rig.events();
            morph::bench::startAllocCount();
            static_cast<void>(rig.runBatch());
            auto const counted = morph::bench::stopAllocCount();
            auto const delivered = rig.events() - eventsBefore;
            REQUIRE(delivered == watchers * kChangesPerBatch);

            morph::bench::Case bench{"fanout", "one changed record fanned out to its watchers"};
            bench.param("connections", connections).param("watchers", watchers);
            bench.time("time per change", samples, "us");
            bench.count("allocations per change", static_cast<double>(counted.allocations) / kChangesPerBatch, "count",
                        0.02);
            bench.count("events delivered per change", static_cast<double>(delivered) / kChangesPerBatch, "events");
            std::println("C={:<5} W={}: {:.2f} us per change, {:.1f} allocations per change", connections, watchers,
                         morph::bench::summarize(samples).median,
                         static_cast<double>(counted.allocations) / kChangesPerBatch);
        }
    }
}

// Retired instructions per change, and per event delivered, for one batch fanned out on the server strand. The meter
// is opened before the rig, so the pool's threads are created after it and counted. W = 5 watchers: the lookup, the
// building and writing of five events per change; W = 0: the lookup alone.
// Each change frees and allocates a block too large for the allocator's per-thread cache, which on some rigs costs up
// to 8% more, so the figure is the lowest over several rigs. The pool's two threads are on the strand's side of the
// change: which of them takes a task, and whether one wakes inside the region, moves the figure too.
constexpr int kInstructionPasses = 7;
constexpr morph::bench::InstructionTolerance kPoolTolerance{.perf = 0.06, .callgrind = 0.06};

TEST_CASE("fan-out benchmark: instructions per change and per event delivered", "[.benchmark][fanout][instructions]") {
    for (std::size_t const watchers : {std::size_t{0}, std::size_t{5}}) {
        for (std::size_t const connections : {std::size_t{10}, std::size_t{1000}}) {
            morph::bench::Case bench{"fanout", "instructions of one changed record fanned out to its watchers"};
            bench.param("connections", connections).param("watchers", watchers);
            auto const perChange = morph::bench::recordInstructions(
                bench, "instructions per change", static_cast<double>(kChangesPerBatch), kPoolTolerance,
                [&] { return std::make_unique<Rig>(connections, watchers); },
                [](std::unique_ptr<Rig>& rig) { static_cast<void>(rig->runBatch()); }, kInstructionPasses);
            if (perChange && watchers > 0) {
                bench.instructions("instructions per event delivered",
                                   perChange->perOperation / static_cast<double>(watchers),
                                   morph::bench::sourceName(perChange->source), perChange->tolerance);
            }
        }
    }
}
