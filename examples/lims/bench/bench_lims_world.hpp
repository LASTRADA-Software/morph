// SPDX-License-Identifier: Apache-2.0
//
// The application both lims benchmarks run: the database it is in, the records in it, and how they are grown. One
// process holds one world; the benchmarks read it at two sizes, the scenario as it is and with a few thousand more
// samples.

#pragma once

#ifndef _WIN32
#include <unistd.h>
#endif

#include <Lightweight/SqlConnection.hpp>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <morph/client/source.hpp>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/session/session.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/result_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims/org/models/org_model.hpp"
#include "lims_screens.hpp"
#include "lims_shell_parts.hpp"
#include "lims_test_support.hpp"
#include "testkit/db_fixture.hpp"

namespace lims::bench {

/// The login the benchmarks run as: the scenario's first supervisor.
inline constexpr std::string_view kUser = "anna";

/// One stop of the walk through the navigator: a screen, and the module whose group lists its entry.
struct NavigatorStop {
    std::string_view module;  ///< The module's id; empty for the group of the screens that belong to none.
    std::string_view screen;  ///< The screen's id.
};

/// The walk both benchmarks time, from the register screen and back to it. The navigator shows one module's entries at
/// a time, so a stop in another module opens that module first, as a user does.
inline constexpr std::array<NavigatorStop, 5> kNavigatorWalk{{
    {.module = "org", .screen = lims::screens::kCompanies},
    {.module = "org", .screen = lims::screens::kAccess},
    {.module = "", .screen = lims::screens::kIgnition},
    {.module = "shell", .screen = lims::screens::kAbout},
    {.module = "", .screen = lims::screens::kRegister},
}};

/// Where the database lives for this process.
struct Store {
    std::string name;        ///< `memory` or `shm`, recorded on every record.
    std::string connection;  ///< The ODBC connection string.
    std::string location;    ///< What the connection resolves to, for the log.
};

/// The environment variable that picks the store: `memory` (the default) or `shm`.
inline constexpr char const* kStoreVariable = "MORPH_LIMS_BENCH_STORE";

/// Sets or removes a variable of this process's environment. Must run before any other thread exists.
/// @param name  The variable.
/// @param value Its value, or null to remove it.
inline void setVariable(char const* name, char const* value) {
#ifdef _WIN32
    static_cast<void>(::_putenv_s(name, value != nullptr ? value : ""));
#else
    if (value != nullptr) {
        ::setenv(name, value, 1);  // NOLINT(concurrency-mt-unsafe): no other thread exists yet.
    } else {
        ::unsetenv(name);  // NOLINT(concurrency-mt-unsafe): as above.
    }
#endif
}

/// Reads the store choice and makes the process use it. Must run before the first database fixture of the process,
/// which reads `ODBC_CONNECTION_STRING` once.
/// @return The store.
inline Store chooseStore() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): runs before any thread of the benchmark exists.
    char const* const chosen = std::getenv(kStoreVariable);
    std::string const name = chosen != nullptr && *chosen != '\0' ? chosen : "memory";
    Store store{.name = name, .connection = {}, .location = {}};
    if (name == "shm") {
#ifdef _WIN32
        throw std::invalid_argument{std::string{kStoreVariable} + "=shm needs /dev/shm, which Windows does not have"};
#else
        auto const path = std::filesystem::path{"/dev/shm"} / ("lims_bench_" + std::to_string(::getpid()) + ".db");
        store.connection = "DRIVER=SQLite3;Database=" + path.string() + ";Timeout=5000";
        store.location = path.string();
#endif
    } else {
        // A shared-cache, memory-only database: every pooled connection opens the same one.
        store.connection = "DRIVER=SQLite3;Database=file:lims_bench?mode=memory&cache=shared;Timeout=5000";
        store.location = "memory (shared cache, name lims_bench)";
    }
    setVariable("ODBC_CONNECTION_STRING", store.connection.c_str());
    return store;
}

/// A principal the model calls of the setup run as.
using As = lims::test::ScopedPrincipal;

/// The lab's definitions and the records the flows start from.
struct World {
    Store store;
    std::unique_ptr<morph::ladder::testkit::DbFixture> database;
    /// One connection held open for the whole run: a memory-only database goes away with its last connection.
    std::unique_ptr<Lightweight::SqlConnection> keeper;
    std::vector<lims::AnalysisVersionId> analyses;
    std::vector<lims::ClientId> clients;
    /// Samples written by `grow`, on top of the scenario's.
    std::size_t extraSamples = 0;
    /// A sample in progress with results, which the screens that need a `sampleId` open.
    std::int64_t openSample = 0;
};

/// A reading of `value` thousandths, as a concentration.
/// @param thousandths The reading times a thousand.
/// @return The exact concentration, at three places.
inline lims::Concentration reading(std::int64_t thousandths) {
    return lims::Concentration{morph::math::Rational{morph::math::Numerator{thousandths},
                                                     morph::math::Denominator{1000}, morph::math::DecimalPlaces{3}}};
}

/// Registers `tech` as an analyst and defines the analyses and clients the samples use.
/// @param world The world.
inline void defineLab(World& world) {
    {
        As const anna{std::string{kUser}};
        lims::OrgModel org;
        org.execute(lims::AssignRole{
            .principal = "tech", .role = lims::LimsRole::Analyst, .company = lims::test::seededCompany(), .site = {}});
    }
    As const tech{"tech"};
    lims::AnalysisCatalogModel catalog;
    for (std::string const name : {"Nitrate", "Nitrite", "Ammonium", "Chloride", "Sulfate"}) {
        world.analyses.push_back(
            catalog.execute(lims::DefineAnalysis{.name = name, .canonicalUnit = "mg_per_L", .decimalPlaces = 3})
                .versionId);
    }
    lims::SampleModel model;
    for (int index = 0; index < 20; ++index) {
        world.clients.push_back(
            model.execute(lims::RegisterClient{.name = "Client " + std::to_string(index)}).clientId);
    }
}

/// How far along a written sample is.
struct SampleShape {
    /// How many results it carries; 0 leaves it just received.
    std::size_t results = 0;
    /// Whether work has started on it, which result capture needs.
    bool inProgress = false;
};

/// One sample, written through its own actions as the bench analyst `tech`.
/// @param world The world.
/// @param index A number that varies the sample.
/// @param shape How far along it is.
/// @return The sample's id.
inline std::int64_t writeSample(World const& world, std::size_t index, SampleShape shape) {
    As const tech{"tech"};
    lims::SampleModel model;
    auto const sample = model.execute(lims::RegisterSample{.siteId = lims::test::seededSite(),
                                                           .clientId = world.clients.at(index % world.clients.size()),
                                                           .reference = "BN-" + std::to_string(index)});
    model.execute(lims::ReceiveSample{});
    if (shape.inProgress || shape.results > 0) {
        model.execute(lims::StartWork{});
    }
    for (std::size_t result = 0; result < shape.results; ++result) {
        model.execute(lims::CaptureConcentration{
            .analysisVersionId = world.analyses.at((index + result) % world.analyses.size()),
            .value = reading(static_cast<std::int64_t>(1000 + (((index * 37) + (result * 11)) % 9000)))});
    }
    return *sample.id;
}

/// Adds samples to the world, each with results, as a lab's day-to-day would.
/// @param world The world.
/// @param count How many to add.
/// @return The number of actions run.
inline std::size_t grow(World& world, std::size_t count) {
    std::size_t actions = 0;
    constexpr std::size_t kResults = 3;
    for (std::size_t index = 0; index < count; ++index) {
        static_cast<void>(writeSample(world, world.extraSamples + index, {.results = kResults, .inProgress = true}));
        actions += 3 + kResults;
    }
    world.extraSamples += count;
    return actions;
}

/// A client acting as one person that calls a model action through a bridge over an in-process backend and waits for
/// the answer, pumping the owner a task at a time so the wait is as long as the call and not rounded to a slice.
class ModelClient {
public:
    /// @param principal The login the calls run as.
    explicit ModelClient(std::string_view principal)
        : _bridge{std::make_unique<morph::backend::LocalBackend>(_workers), _owner} {
        morph::session::Context session;
        session.principal = std::string{principal};
        _bridge.setDefaultSession(std::move(session));
    }

    /// Runs `action` on a `Model` and waits for its answer.
    /// @tparam Model The model type.
    /// @tparam Action The action type.
    /// @param action The action.
    /// @return The action's result.
    /// @throws The action's own failure, or `std::runtime_error` when it does not finish within 30 s.
    template <typename Model, typename Action>
    morph::model::ActionTraits<Action>::Result call(Action action) {
        using Result = morph::model::ActionTraits<Action>::Result;
        morph::bridge::BridgeHandler<Model> handler{_bridge, &_owner};
        std::optional<Result> answer;
        std::exception_ptr failure;
        bool done = false;
        handler.execute(std::move(action))
            .then([&answer, &done](Result result) {
                answer = std::move(result);
                done = true;
            })
            .onError([&failure, &done](std::exception_ptr error) {
                failure = std::move(error);
                done = true;
            });
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
        while (!done && std::chrono::steady_clock::now() < deadline) {
            if (!_owner.runOnce()) {
                std::this_thread::sleep_for(std::chrono::microseconds{20});
            }
        }
        if (failure) {
            std::rethrow_exception(failure);
        }
        if (!answer) {
            throw std::runtime_error{"lims bench: an action did not finish within 30 s"};
        }
        return std::move(*answer);
    }

private:
    morph::exec::ThreadPoolExecutor _workers{1};
    morph::exec::MainThreadExecutor _owner;
    morph::bridge::Bridge _bridge;
};

/// Verifies every result of a sample as `anna`, who is not the analyst that captured them.
/// @param sampleId The sample.
inline void verifyAll(std::int64_t sampleId) {
    As const anna{std::string{kUser}};
    lims::SampleModel model;
    model.execute(lims::OpenSample{.sampleId = lims::SampleId{sampleId}});
    for (auto const& result : model.execute(lims::ListResults{}).results) {
        model.execute(lims::VerifyResult{.resultId = result.id});
    }
}

/// How many samples the second pass of a benchmark adds: `MORPH_LIMS_BENCH_EXTRA`, 2000 when unset. 0 repeats the
/// first pass on the same data, which shows what the first pass alone changes.
/// @return The number of samples.
inline std::size_t extraSamplesWanted() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread of the benchmark exists.
    char const* const chosen = std::getenv("MORPH_LIMS_BENCH_EXTRA");
    return chosen != nullptr && *chosen != '\0' ? static_cast<std::size_t>(std::strtoull(chosen, nullptr, 10)) : 2000;
}

/// How long opening a world took, by step, in milliseconds.
struct OpenTimes {
    double migrate = 0;   ///< Dropping every table and applying the schema's migrations.
    double scenario = 0;  ///< Writing the mockups' scenario through the models.
    double lab = 0;       ///< Defining the analyses and clients and writing the sample the screens open.
};

/// Makes the store, migrates it, writes the scenario and defines the lab's analyses, as a local `lims` client with
/// `LIMS_SCENARIO=1` does. Prints where the database lives.
/// @param world The world to open.
/// @return What each step took.
inline OpenTimes openWorld(World& world) {
    using Clock = std::chrono::steady_clock;
    auto const since = [](Clock::time_point began) {
        return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
    };
    OpenTimes times;
    world.store = chooseStore();
    std::println("lims bench: database {}\nlims bench: connection {}", world.store.location, world.store.connection);
    auto began = Clock::now();
    Lightweight::SqlConnection::SetDefaultConnectionString(Lightweight::SqlConnectionString{world.store.connection});
    world.keeper = std::make_unique<Lightweight::SqlConnection>();
    world.database = std::make_unique<morph::ladder::testkit::DbFixture>();
    times.migrate = since(began);
    // The scenario is written by the app's own set-up, exactly as `LIMS_SCENARIO=1 lims` writes it.
    setVariable("LIMS_SCENARIO", "1");
    began = Clock::now();
    lims::screens::prepareLocal(kUser);
    times.scenario = since(began);
    setVariable("LIMS_SCENARIO", nullptr);
    began = Clock::now();
    defineLab(world);
    world.openSample = writeSample(world, 700000, {.results = 3, .inProgress = true});
    times.lab = since(began);
    return times;
}

}  // namespace lims::bench
