// SPDX-License-Identifier: Apache-2.0
//
// lims as a whole application, in memory: the models run in process through local mode over an in-memory SQLite, the
// scenario's records and a grown number of samples in it, and the client screens mount through the real client stack
// on the recording backend. Hidden; run it by tag on a Release build:
//
//   ladder_lims_bench "[.benchmark]"
//
// Records go to MORPH_BENCH_OUT (docs/spec/benchmarks.md) as suite `lims`. Every interaction a scenario times is first
// REQUIREd to have taken effect, so a step that did nothing cannot be timed as if it had.

#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <morph/client/source.hpp>
#include <morph/ui/value.hpp>
#include <print>
#include <string>
#include <string_view>
#include <testkit/screen_harness.hpp>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench_lims_world.hpp"
#include "lims_shell_parts.hpp"
#include "shell_screens.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using lims::bench::World;
using morph::client::LocalApp;
using morph::client::LocalSetup;
using morph::examples::testing::PumpMode;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using morph::ui::ParamMap;
using morph::ui::Value;

constexpr int kWarmup = 2;
constexpr int kMountRuns = 10;
constexpr int kFlowRuns = 8;

double millisSince(Clock::time_point began) {
    return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
}

/// lims in local mode, set up as the generic client sets it up.
LocalApp limsApp() {
    LocalApp app{.name = "lims", .bundle = &lims::screens::bundle, .setUp = {}};
    app.setUp = [](LocalSetup const& setup) { lims::screens::prepareLocal(setup.user); };
    return app;
}

LocalSetup asUser() { return LocalSetup{.db = {}, .user = std::string{lims::bench::kUser}}; }

std::size_t widgetsAlive(ScreenHarness& harness) {
    std::string const dump = harness.backend().dump();
    return static_cast<std::size_t>(std::ranges::count(dump, '\n'));
}

/// Pumps the harness until its backend has been quiet for `quiet`, and says when the last operation happened.
/// @return Milliseconds from `since` to the last backend operation.
double settle(ScreenHarness& harness, Clock::time_point since,
              std::chrono::milliseconds quiet = std::chrono::milliseconds{60}) {
    auto size = harness.backend().log().size();
    auto lastGrowth = Clock::now();
    for (;;) {
        bool const grew =
            harness.waitFor([&] { return harness.backend().log().size() != size; }, std::chrono::milliseconds{10});
        if (grew) {
            size = harness.backend().log().size();
            lastGrowth = Clock::now();
        } else if (Clock::now() - lastGrowth >= quiet) {
            break;
        }
    }
    return std::chrono::duration<double, std::milli>(lastGrowth - since).count();
}

bool anyTextStartsWith(ScreenHarness& harness, std::string_view prefix) {
    return std::ranges::any_of(harness.backend().all("Text"),
                               [&](int widget) { return harness.backend().prop(widget, "text").starts_with(prefix); });
}

std::string headerOf(ScreenHarness& harness) { return harness.text("header").value_or(""); }

/// A case of suite `lims` at the current size and store.
morph::bench::Case caseOf(World const& world, std::string const& name, std::size_t samples) {
    morph::bench::Case bench{"lims", name};
    bench.param("samples", samples).param("store", world.store.name);
    return bench;
}

/// The params a screen is opened with.
ParamMap paramsFor(std::string_view screen, std::int64_t sampleId) {
    if (screen == lims::screens::kLifecycle || screen == lims::screens::kResults || screen == lims::screens::kSample) {
        return ParamMap{{"sampleId", Value{sampleId}}};
    }
    return {};
}

// ── scenarios ────────────────────────────────────────────────────────────────

void benchBundle(World const& world, std::size_t samples) {
    auto const timings = morph::bench::repeat({.warmup = 1, .runs = 5}, [] {
        auto const bundle = lims::screens::bundle();
        REQUIRE(bundle.has_value());
    });
    caseOf(world, "build the bundle", samples).time("wall", timings);
}

/// Mounts one screen after another on a fresh application each, as a client's first screen.
void benchMounts(World const& world, std::size_t samples) {
    for (std::string const& screen : lims::screens::allScreenIds()) {
        std::vector<double> mount;
        std::vector<double> settled;
        std::size_t widgets = 0;
        std::size_t ops = 0;
        for (int run = 0; run < kWarmup + kMountRuns; ++run) {
            auto const began = Clock::now();
            ScreenHarness harness{limsApp(), screen,     RigMode::Local,   paramsFor(screen, world.openSample),
                                  asUser(),  "expanded", PumpMode::Precise};
            double const mounted = millisSince(began);
            double const quiet = settle(harness, began);
            // The screen asked for is the one mounted, and nothing it did was reported as a problem.
            REQUIRE(harness.mounted().back() == screen);
            for (std::string const& problem : harness.problems()) {
                UNSCOPED_INFO(problem);
            }
            REQUIRE(harness.problems().empty());
            REQUIRE(harness.backend().log().size() > 10);
            if (run >= kWarmup) {
                mount.push_back(mounted);
                settled.push_back(quiet);
                widgets = widgetsAlive(harness);
                ops = harness.backend().log().size();
            }
        }
        auto bench = caseOf(world, "mount " + screen, samples);
        bench.time("mount", mount);
        bench.time("settled", settled);
        bench.count("widgets", static_cast<double>(widgets));
        bench.count("backend ops", static_cast<double>(ops));
        std::println("mount {:<22} widgets {:>5}  ops {:>5}  mount {:>8.2f} ms  settled {:>8.2f} ms", screen, widgets,
                     ops, morph::bench::summarize(mount).median, morph::bench::summarize(settled).median);
    }
}

/// One flow, step by step: each step's time, and the backend operations it caused.
class Flow {
public:
    Flow(ScreenHarness& harness, std::vector<std::string>& names) : _harness{&harness}, _names{&names} {}

    /// Runs `act`, waits for `done`, and records the time to `done` and the operations up to quiet.
    void step(std::string const& name, std::function<void()> const& act, std::function<bool()> const& done) {
        auto const opsBefore = _harness->backend().log().size();
        auto const began = Clock::now();
        act();
        bool const took = _harness->waitFor(done);
        double const millis = millisSince(began);
        INFO("step: " << name);
        for (std::string const& problem : _harness->problems()) {
            UNSCOPED_INFO(problem);
        }
        REQUIRE(took);
        static_cast<void>(settle(*_harness, began));
        _times.push_back(millis);
        _ops.push_back(_harness->backend().log().size() - opsBefore);
        if (_names->size() < _times.size()) {
            _names->push_back(name);
        }
    }

    [[nodiscard]] std::vector<double> const& times() const { return _times; }
    [[nodiscard]] std::vector<std::size_t> const& ops() const { return _ops; }

private:
    ScreenHarness* _harness;
    std::vector<std::string>* _names;
    std::vector<double> _times;
    std::vector<std::size_t> _ops;
};

/// Collects the runs of a flow and writes them as one case.
class FlowResults {
public:
    void add(Flow const& flow) {
        if (_times.empty()) {
            _times.resize(flow.times().size());
            _ops = flow.ops();
        }
        REQUIRE(flow.times().size() == _times.size());
        for (std::size_t step = 0; step < flow.times().size(); ++step) {
            _times[step].push_back(flow.times()[step]);
        }
        _total.push_back(std::ranges::fold_left(flow.times(), 0.0, std::plus<>{}));
        // The operation counts are those of the last run; `ops` below says whether the runs agreed.
        _opsAgree = _opsAgree && flow.ops() == _ops;
        _ops = flow.ops();
    }

    void write(World const& world, std::size_t samples, std::string const& name,
               std::vector<std::string> const& stepNames) const {
        auto bench = caseOf(world, name, samples);
        bench.time("total", _total);
        std::size_t totalOps = 0;
        for (std::size_t step = 0; step < _times.size(); ++step) {
            bench.time("step " + std::to_string(step + 1) + " " + stepNames[step], _times[step]);
            bench.count("ops " + std::to_string(step + 1) + " " + stepNames[step], static_cast<double>(_ops[step]));
            totalOps += _ops[step];
        }
        bench.count("ops total", static_cast<double>(totalOps));
        std::println("{} (samples {}): total {:.1f} ms, ops {}{}", name, samples,
                     morph::bench::summarize(_total).median, totalOps, _opsAgree ? "" : "  [ops varied between runs]");
        for (std::size_t step = 0; step < _times.size(); ++step) {
            std::println("    {:<28} {:>9.2f} ms  {:>5} ops", stepNames[step],
                         morph::bench::summarize(_times[step]).median, _ops[step]);
        }
    }

private:
    std::vector<std::vector<double>> _times;
    std::vector<double> _total;
    std::vector<std::size_t> _ops;
    bool _opsAgree = true;
};

/// Register a client and a sample on the registration screen, which opens its lifecycle; then receive and start it.
void benchRegisterFlow(World const& world, std::size_t samples) {
    FlowResults results;
    std::vector<std::string> names;
    for (int run = 0; run < kWarmup + kFlowRuns; ++run) {
        ScreenHarness harness{
            limsApp(),        std::string{lims::screens::kRegister}, RigMode::Local, {}, asUser(), "expanded",
            PumpMode::Precise};
        static_cast<void>(settle(harness, Clock::now()));
        Flow flow{harness, names};
        flow.step(
            "register a client",
            [&] {
                harness.edit("clientName", "Bench client " + std::to_string(run));
                harness.click("registerClient");
            },
            [&] { return harness.text("clientId").value_or("").starts_with("Client "); });
        int const sites = harness.find("Table", "sites").value();
        flow.step(
            "select a site and name the sample",
            [&] {
                REQUIRE(harness.waitFor([&] {
                    return std::ranges::any_of(harness.backend().children(sites),
                                               [&](int row) { return harness.backend().hasProp(row, "rowKey"); });
                }));
                harness.backend().selectRows(sites, {morph::ui::Key{std::int64_t{1}}});
                harness.edit("reference", "BN-flow-" + std::to_string(run));
            },
            [&] {
                return harness.backend().prop(*harness.backend().find("Button", "testId", "registerSample"),
                                              "enabled") != "false";
            });
        flow.step(
            "register the sample", [&] { harness.click("registerSample"); },
            [&] { return harness.mounted().size() == 2 && headerOf(harness).contains("Registered (v1)"); });
        REQUIRE(harness.mounted().back() == lims::screens::kLifecycle);
        flow.step(
            "receive", [&] { harness.click("receive"); }, [&] { return headerOf(harness).contains("Received (v2)"); });
        flow.step(
            "start work", [&] { harness.click("start"); },
            [&] { return headerOf(harness).contains("InProgress (v3)"); });
        REQUIRE(harness.problems().empty());
        if (run >= kWarmup) {
            results.add(flow);
        }
    }
    results.write(world, samples, "flow: register a sample and start work", names);
}

/// Open the results of a sample in progress, type a reading and read the model's reported value, capture it, and
/// re-capture it.
void benchResultFlow(World const& world, std::size_t samples) {
    FlowResults results;
    std::vector<std::string> names;
    for (int run = 0; run < kWarmup + kFlowRuns; ++run) {
        std::int64_t const sampleId = lims::bench::writeSample(world, 900000 + static_cast<std::size_t>(run),
                                                               {.results = 0, .inProgress = true});
        auto const began = Clock::now();
        ScreenHarness harness{limsApp(),        std::string{lims::screens::kResults},
                              RigMode::Local,   paramsFor(lims::screens::kResults, sampleId),
                              asUser(),         "expanded",
                              PumpMode::Precise};
        double const opened = millisSince(began);
        static_cast<void>(settle(harness, began));
        REQUIRE(harness.waitFor([&] { return harness.text("analyses").has_value(); }));
        Flow flow{harness, names};
        auto const reported = [&](std::string_view expected) {
            return [&harness, expected] {
                harness.advance(std::chrono::milliseconds{300});
                return harness.text("reported") == expected;
            };
        };
        flow.step(
            "type a reading and preview it",
            [&] {
                harness.editField("capture", "analysisVersionId", std::to_string(*world.analyses.front()));
                harness.editField("capture", "value", "1.25");
            },
            reported("Reported 1.250 mg/L"));
        flow.step(
            "capture the result", [&] { REQUIRE(harness.submitForm("capture")); },
            [&] { return anyTextStartsWith(harness, "1.250"); });
        flow.step(
            "re-capture it",
            [&] {
                auto const entry = harness.find("TextInput", "recapture");
                REQUIRE(entry);
                harness.backend().submit(*entry, "13.000");
            },
            [&] { return anyTextStartsWith(harness, "13.000"); });
        REQUIRE(harness.problems().empty());
        static_cast<void>(opened);
        if (run >= kWarmup) {
            results.add(flow);
        }
    }
    results.write(world, samples, "flow: capture a result", names);
}

/// Submit a sample whose results are captured for verification, and publish it once they are verified.
void benchPublishFlow(World const& world, std::size_t samples) {
    FlowResults results;
    std::vector<std::string> names;
    for (int run = 0; run < kWarmup + kFlowRuns; ++run) {
        std::int64_t const sampleId = lims::bench::writeSample(world, 800000 + static_cast<std::size_t>(run),
                                                               {.results = 2, .inProgress = true});
        ScreenHarness harness{limsApp(),        std::string{lims::screens::kLifecycle},
                              RigMode::Local,   paramsFor(lims::screens::kLifecycle, sampleId),
                              asUser(),         "expanded",
                              PumpMode::Precise};
        static_cast<void>(settle(harness, Clock::now()));
        REQUIRE(headerOf(harness).contains("InProgress"));
        Flow flow{harness, names};
        flow.step(
            "submit for verification", [&] { harness.click("submit"); },
            [&] { return !headerOf(harness).contains("InProgress"); });
        lims::bench::verifyAll(sampleId);
        flow.step(
            "publish", [&] { harness.click("publish"); }, [&] { return headerOf(harness).contains("Published"); });
        REQUIRE(harness.problems().empty());
        if (run >= kWarmup) {
            results.add(flow);
        }
    }
    results.write(world, samples, "flow: submit and publish a sample", names);
}

/// Opens @p module in the navigator unless the entry of @p screen shows already, outside any step's time: a hidden
/// entry takes no click.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the module, then the screen it lists, as `NavigatorStop` has them.
void openModuleOf(ScreenHarness& harness, std::string_view module, std::string_view screen) {
    auto const entryShown = [&harness, entry = "nav_" + std::string{screen}] {
        auto const shell = harness.find("Row", "shell");
        auto const button = harness.find("Button", entry);
        return shell && button && harness.shownUnder(*shell, *button);
    };
    if (!entryShown()) {
        harness.click("nav_module_" + std::string{module});
        static_cast<void>(settle(harness, Clock::now()));
    }
    INFO("navigator entry of " << screen);
    REQUIRE(entryShown());
}

/// Walk the navigator from one screen to the next, which unmounts one and mounts the other inside one shell.
void benchNavigationFlow(World const& world, std::size_t samples) {
    FlowResults results;
    std::vector<std::string> names;
    for (int run = 0; run < kWarmup + kFlowRuns; ++run) {
        ScreenHarness harness{
            limsApp(),        std::string{lims::screens::kRegister}, RigMode::Local, {}, asUser(), "expanded",
            PumpMode::Precise};
        static_cast<void>(settle(harness, Clock::now()));
        Flow flow{harness, names};
        for (auto const& [module, screen] : lims::bench::kNavigatorWalk) {
            std::string const id{screen};
            openModuleOf(harness, module, id);
            flow.step(
                "open " + id, [&] { harness.click("nav_" + id); },
                [&harness, id] { return harness.mounted().back() == id; });
        }
        REQUIRE(harness.problems().empty());
        if (run >= kWarmup) {
            results.add(flow);
        }
    }
    results.write(world, samples, "flow: walk the navigator", names);
}

/// The lab's list, search and count actions, called through a bridge over the local backend: the part of a screen's
/// cost that grows with the data.
void benchModelCalls(World const& world, std::size_t samples) {
    lims::bench::ModelClient client{lims::bench::kUser};
    auto const company = lims::test::seededCompany();
    auto const timeCall = [&](std::string const& name, std::function<std::size_t()> const& call) {
        std::size_t rows = 0;
        auto const timings = morph::bench::repeat({.warmup = 3, .runs = 30}, [&] { rows = call(); });
        // A call that found nothing would time an empty path.
        REQUIRE(rows > 0);
        auto bench = caseOf(world, name, samples);
        bench.time("wall", timings);
        bench.count("rows returned", static_cast<double>(rows));
        std::println("model call {:<28} rows {:>6}  {:>8.3f} ms", name, rows, morph::bench::summarize(timings).median);
    };
    timeCall("model: list samples", [&] { return client.call<lims::SampleModel>(lims::ListSamples{}).rows.size(); });
    timeCall("model: search samples, many hits", [&] {
        return client.call<lims::SampleDirectoryModel>(lims::SearchSamples{.query = "BN-", .company = company})
            .hits.size();
    });
    timeCall("model: search samples, one hit", [&] {
        return client.call<lims::SampleDirectoryModel>(lims::SearchSamples{.query = "BN-flow-1", .company = company})
            .hits.size();
    });
}

void benchAll(World const& world, std::size_t samples) {
    std::println("\n== lims benchmark: {} extra samples, store {} ==", samples, world.store.name);
    benchBundle(world, samples);
    benchMounts(world, samples);
    benchRegisterFlow(world, samples);
    benchResultFlow(world, samples);
    benchPublishFlow(world, samples);
    benchNavigationFlow(world, samples);
    benchModelCalls(world, samples);
}

}  // namespace

TEST_CASE("lims benchmark: the application in memory", "[.benchmark][lims]") {
    World world;
    auto const opened = lims::bench::openWorld(world);
    caseOf(world, "migrate an empty database", 0).time("wall", {opened.migrate});
    caseOf(world, "seed the mockups' scenario", 0).time("wall", {opened.scenario});
    std::println("lims bench: migrated in {:.0f} ms, scenario in {:.0f} ms, lab defined in {:.0f} ms", opened.migrate,
                 opened.scenario, opened.lab);

    benchAll(world, 0);

    std::size_t const kGrow = lims::bench::extraSamplesWanted();
    auto const began = Clock::now();
    std::size_t const actions = lims::bench::grow(world, kGrow);
    double const growMillis = millisSince(began);
    caseOf(world, "grow the lab by samples", kGrow).time("wall", {growMillis});
    caseOf(world, "grow the lab by samples", kGrow).count("actions", static_cast<double>(actions));
    std::println("lims bench: {} samples, {} actions in {:.1f} s", kGrow, actions, growMillis / 1000.0);

    benchAll(world, kGrow);
}
