// SPDX-License-Identifier: Apache-2.0
//
// The types of a job, its registration, `prepare` and the job store (docs/spec/core/jobs.md). Time comes from an
// installed clock.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/procedure.hpp>
#include <morph/jobs/job.hpp>
#include <morph/jobs/job_store.hpp>
#include <morph/testing/job_store_conformance.hpp>
#include <morph/util/json_write.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// File-scope, not anonymous-namespaced: glaze's reflection of an action needs a type with linkage.
// NOLINTBEGIN(misc-use-internal-linkage)
struct JobsCursor {
    std::int64_t after = 0;
};
struct JobsSummary {
    std::int64_t rows = 0;
};
struct JobsExport {
    std::string site;
    std::optional<JobsCursor> resume;
};
struct JobsMail {
    std::string to;
};
struct JobsCount {
    int until = 0;
};
struct JobsExportModel {
    morph::jobs::Step<JobsSummary, JobsCursor> execute(JobsExport const& action) {
        if (!action.resume) {
            return {.next = JobsCursor{.after = 10}, .progress = {.done = 10, .total = 20}};
        }
        return {.result = JobsSummary{.rows = 20}, .progress = {.done = 20, .total = 20}};
    }
    JobsSummary execute(JobsMail const& /*action*/) { return {}; }
    JobsSummary execute(JobsCount const& action) { return {.rows = action.until}; }
};
struct JobsAccountTouch {
    std::string account;
};
struct JobsAccountModel {
    JobsSummary execute(JobsAccountTouch const& /*action*/) { return {}; }
};
struct JobsProcedure {
    int amount = 0;
};
// NOLINTEND(misc-use-internal-linkage)

template <>
struct morph::model::ModelFacts<JobsExportModel> {
    static constexpr bool stateless = true;
};
template <>
struct morph::model::ModelKeyTraits<JobsAccountModel> {
    using PrimaryKey = std::string;
};
BRIDGE_KEY_FROM(JobsAccountTouch, &JobsAccountTouch::account);

namespace {
// A procedure's parameters live in its host's frame until it has settled.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters)
core::async::Task<JobsSummary> runJobsProcedure(JobsProcedure const& action, morph::procedure::ProcedureContext&) {
    co_return JobsSummary{.rows = action.amount};
}
constexpr morph::jobs::JobOptions kMailOptions{.lane = morph::jobs::Lane::PerAction,
                                               .repeat = morph::jobs::Repeat{.attempts = 3}};
}  // namespace

BRIDGE_REGISTER_MODEL(JobsExportModel, "Jobs_ExportModel")
BRIDGE_REGISTER_ACTION(JobsExportModel, JobsExport, "Jobs_Export")
BRIDGE_REGISTER_ACTION(JobsExportModel, JobsMail, "Jobs_Mail")
BRIDGE_REGISTER_ACTION(JobsExportModel, JobsCount, "Jobs_Count")
BRIDGE_REGISTER_MODEL(JobsAccountModel, "Jobs_AccountModel")
BRIDGE_REGISTER_ACTION(JobsAccountModel, JobsAccountTouch, "Jobs_AccountTouch")
BRIDGE_REGISTER_PROCEDURE(JobsProcedure, runJobsProcedure, "Jobs_Procedure")

// The three ways to give the options: a value in parentheses, a named constant, and none.
BRIDGE_REGISTER_JOB(JobsExportModel, JobsExport, (morph::jobs::JobOptions{.lane = morph::jobs::Lane::PerPrincipal}))
BRIDGE_REGISTER_JOB(JobsExportModel, JobsMail, kMailOptions)
BRIDGE_REGISTER_JOB(JobsExportModel, JobsCount)
BRIDGE_REGISTER_JOB(JobsAccountModel, JobsAccountTouch, morph::jobs::JobOptions{})
BRIDGE_REGISTER_JOB(morph::procedure::Procedures, JobsProcedure, morph::jobs::JobOptions{})

using namespace std::chrono_literals;
using morph::jobs::IJobStore;
using morph::jobs::JobOptions;
using morph::jobs::JobQuery;
using morph::jobs::JobRecord;
using morph::jobs::JobState;
using morph::jobs::Lane;
using morph::jobs::MemoryJobStore;
using morph::jobs::prepare;
using morph::jobs::Repeat;
using morph::jobs::ScheduleState;
using morph::jobs::detail::Registration;
using morph::testing::jobStoreConformance;
using morph::time::DateTime;

TEST_CASE("jobs: a registered action is known with its options and whether it is stepped", "[jobs]") {
    auto const& registry = morph::jobs::detail::registry();
    auto const* stepped = registry.find("Jobs_ExportModel", "Jobs_Export");
    REQUIRE(stepped != nullptr);
    CHECK(stepped->endStep != nullptr);
    CHECK(stepped->options == JobOptions{.lane = Lane::PerPrincipal});
    // Not repeatable unless the action says so.
    CHECK_FALSE(stepped->options.repeat);

    auto const* mail = registry.find("Jobs_ExportModel", "Jobs_Mail");
    REQUIRE(mail != nullptr);
    CHECK(mail->endStep == nullptr);
    CHECK(mail->options == kMailOptions);

    REQUIRE(registry.find("Jobs_ExportModel", "Jobs_Count") != nullptr);
    CHECK(registry.find("Jobs_ExportModel", "Jobs_Count")->options == JobOptions{});
    CHECK(registry.find("Jobs_AccountModel", "Jobs_AccountTouch") != nullptr);
    CHECK(registry.find("morph.Procedures", "Jobs_Procedure") != nullptr);
    CHECK(registry.find("Jobs_AccountModel", "Jobs_Export") == nullptr);
}

TEST_CASE("jobs: one pair has one set of options", "[jobs]") {
    morph::jobs::detail::Registry registry;
    Registration const first{.modelType = "M", .actionType = "A", .options = {.lane = Lane::PerAction}};
    registry.add(first);
    // The same again, from another translation unit, is the ordinary case.
    CHECK_NOTHROW(registry.add(first));
    CHECK_THROWS_AS(registry.add({.modelType = "M", .actionType = "A", .options = {.repeat = Repeat{}}}),
                    std::logic_error);
    CHECK(registry.find("M", "A")->options == first.options);
    // The same action on another model is a job of its own.
    CHECK_NOTHROW(registry.add({.modelType = "N", .actionType = "A", .options = {.repeat = Repeat{}}}));
    CHECK(registry.find("M", "A")->options == first.options);
    CHECK(registry.find("N", "A")->options.repeat == Repeat{});
}

TEST_CASE("jobs: an option is accepted at its limit and refused one past it", "[jobs]") {
    using morph::jobs::detail::laneKnown;
    using morph::jobs::detail::repeatInRange;
    using morph::jobs::detail::timesInRange;
    auto const repeat = [](Repeat value) { return repeatInRange({.repeat = value}); };
    CHECK(repeatInRange({}));
    CHECK(repeat({}));
    CHECK(repeat({.attempts = 2}));
    CHECK_FALSE(repeat({.attempts = 1}));
    CHECK(repeat({.attempts = 100}));
    CHECK_FALSE(repeat({.attempts = 101}));
    CHECK(repeat({.first = 1ms}));
    CHECK_FALSE(repeat({.first = 0ms}));
    CHECK(repeat({.first = 1ms, .most = 1ms}));
    CHECK_FALSE(repeat({.first = 2ms, .most = 1ms}));
    CHECK(repeat({.first = 24h, .most = 24h}));
    CHECK_FALSE(repeat({.most = 24h + 1ms}));

    CHECK(timesInRange({}));
    CHECK(timesInRange({.stepTimeout = 1ms}));
    CHECK_FALSE(timesInRange({.stepTimeout = 0ms}));
    CHECK(timesInRange({.stepTimeout = 24h}));
    CHECK_FALSE(timesInRange({.stepTimeout = 24h + 1ms}));
    CHECK(timesInRange({.keepFor = 1min}));
    CHECK_FALSE(timesInRange({.keepFor = 59s}));
    CHECK(timesInRange({.keepFor = std::chrono::days{3650}}));
    CHECK_FALSE(timesInRange({.keepFor = std::chrono::days{3650} + 1s}));

    CHECK(laneKnown({.lane = Lane::PerAction}));
    CHECK_FALSE(laneKnown({.lane = static_cast<Lane>(3)}));
}

TEST_CASE("jobs: an action and its result are stepped together or not at all", "[jobs]") {
    using morph::jobs::Step;
    using morph::jobs::detail::Shape;
    using morph::jobs::detail::ShapeOf;
    using Stepped = Step<JobsSummary, JobsCursor>;
    struct OtherResume {
        std::optional<int> resume;
    };
    struct Flag {
        bool resume = false;
    };
    STATIC_CHECK(ShapeOf<JobsExport, Stepped>::value == Shape::Stepped);
    STATIC_CHECK(ShapeOf<JobsMail, JobsSummary>::value == Shape::OneStep);
    STATIC_CHECK(ShapeOf<JobsMail, Stepped>::value == Shape::Mismatched);
    STATIC_CHECK(ShapeOf<JobsExport, JobsSummary>::value == Shape::Mismatched);
    // The cursor's two types must be one.
    STATIC_CHECK(ShapeOf<OtherResume, Stepped>::value == Shape::Mismatched);
    // A member that only shares the name is the action's own.
    STATIC_CHECK(ShapeOf<Flag, JobsSummary>::value == Shape::OneStep);
}

// Recorded by the probe in tests/CMakeLists.txt.
TEST_CASE("jobs: a registration that cannot run is refused by the compiler", "[jobs]") {
    std::string_view const refused = MORPH_JOB_REGISTRATION_PROBE;
#if defined(_MSC_VER) && !defined(__clang__)
    CHECK(refused != "compiled");
    CHECK_FALSE(refused.empty());
#else
    CHECK(refused == "shape instance repeat times lane secret ");
#endif
}

TEST_CASE("jobs: what a step returns round-trips as the action's result", "[jobs]") {
    using Traits = morph::model::ActionTraits<JobsExport>;
    JobsExportModel model;
    auto const first = Traits::resultFromJson(Traits::resultToJson(model.execute(JobsExport{.site = "s"})));
    CHECK_FALSE(first.result);
    REQUIRE(first.next);
    CHECK(first.next->after == 10);
    CHECK(first.progress.total == 20);
    auto const last = Traits::resultFromJson(
        Traits::resultToJson(model.execute(JobsExport{.site = "s", .resume = JobsCursor{.after = 10}})));
    CHECK_FALSE(last.next);
    REQUIRE(last.result);
    CHECK(last.result->rows == 20);
}

TEST_CASE("jobs: prepare builds a queued row and nothing else", "[jobs]") {
    DateTime const now{std::chrono::sys_days{std::chrono::year{2027} / 3 / 1}, 12h};
    morph::time::ScopedNowOverride const clock{[now] { return now; }};
    auto const job = prepare<JobsExportModel>(JobsExport{.site = "a\"b\x01"},
                                              {.principal = "ann", .dedupKey = "export:1", .locale = "de"});
    CHECK(job.id.size() == 36);
    CHECK(job.id.starts_with("job:"));
    CHECK(job.id.find_first_not_of("0123456789abcdef", 4) == std::string::npos);
    CHECK(job.principal == "ann");
    CHECK(job.dedupKey == "export:1");
    CHECK(job.locale == "de");
    CHECK(job.state == JobState::Queued);
    CHECK_FALSE(job.begun);
    CHECK(job.step == 1);
    CHECK(job.attempt == 0);
    CHECK(job.createdAt == now);
    CHECK(job.readyAt == now);
    CHECK(job.modelType == "Jobs_ExportModel");
    CHECK(job.actionType == "Jobs_Export");
    CHECK(job.schema == morph::model::payloadFingerprint<JobsExport>());
    CHECK(morph::model::ActionTraits<JobsExport>::fromJson(job.payload).site == "a\"b\x01");

    auto const later =
        prepare<JobsExportModel>(JobsExport{}, {.principal = "ann", .readyAt = DateTime{now.value + 1h}});
    CHECK(later.createdAt == now);
    CHECK(later.readyAt == DateTime{now.value + 1h});
    CHECK(later.id != job.id);
}

TEST_CASE("jobs: prepare refuses a job of nobody and a key it may not use", "[jobs]") {
    auto const with = [](morph::jobs::PrepareOptions options) {
        return prepare<JobsExportModel>(JobsMail{}, std::move(options));
    };
    CHECK_THROWS_AS(with({}), std::invalid_argument);
    CHECK(with({.anonymous = true}).principal.empty());
    CHECK(with({.principal = "ann", .dedupKey = std::string(256, 'k')}).dedupKey.size() == 256);
    CHECK_THROWS_AS(with({.principal = "ann", .dedupKey = std::string(257, 'k')}), std::invalid_argument);
    CHECK_THROWS_AS(with({.principal = "ann", .dedupKey = "schedule:x"}), std::invalid_argument);
    CHECK_NOTHROW(with({.principal = "ann", .dedupKey = "schedule"}));
}

TEST_CASE("jobs: a job's lane is its action's and, when asked, its principal's", "[jobs]") {
    auto const exportOf = [](std::string principal) {
        return prepare<JobsExportModel>(JobsExport{}, {.principal = std::move(principal), .anonymous = true}).lane;
    };
    auto const mailOf = [](std::string principal) {
        return prepare<JobsExportModel>(JobsMail{}, {.principal = std::move(principal)}).lane;
    };
    CHECK_FALSE(exportOf("ann").empty());
    CHECK(exportOf("ann") == exportOf("ann"));
    CHECK(exportOf("ann") != exportOf("ben"));
    CHECK(exportOf("ann") != exportOf(""));
    CHECK_FALSE(mailOf("ann").empty());
    CHECK(mailOf("ann") == mailOf("ben"));
    CHECK(mailOf("ann") != exportOf("ann"));
    CHECK(prepare<JobsExportModel>(JobsCount{}, {.principal = "ann"}).lane.empty());

    // Names that join to the same text are not one lane.
    auto const laneOf = [](std::string_view model, std::string_view action, std::string principal) {
        return morph::jobs::detail::prepareRow({.modelType = model,
                                                .actionType = action,
                                                .lane = Lane::PerPrincipal,
                                                .payload = "{}",
                                                .schema = ""},
                                               {.principal = std::move(principal)})
            .lane;
    };
    CHECK(laneOf("M", "A\",\"b", "c") != laneOf("M", "A", "b\",\"c"));
    CHECK(laneOf("M", "A", "b") != laneOf("MA", "", "b"));
}

TEST_CASE("jobs: a row and a schedule's state round-trip through JSON", "[jobs]") {
    auto const full = morph::testing::detail::fullRow("job:1");
    auto const text = morph::json::write(full);
    REQUIRE(text);
    JobRecord read;
    REQUIRE_FALSE(glz::read_json(read, *text));
    CHECK(morph::json::write(read).value() == *text);
    CHECK(read.principal == full.principal);
    CHECK(read.metadata == full.metadata);
    CHECK(read.expiresAt == full.expiresAt);
    CHECK(read.step == full.step);

    // The numbers are the stored format.
    CHECK(text->contains(R"("state":4)"));
    CHECK(text->contains(R"("requested":2)"));

    // A member an older build did not write is its default, and one a newer build added is ignored.
    JobRecord sparse;
    REQUIRE_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(sparse, R"({"id":"x","shape":[1]})"));
    CHECK(sparse.id == "x");
    CHECK(sparse.step == 1);
    CHECK(sparse.state == JobState::Queued);

    ScheduleState const state{.id = "a\"\x02", .last = DateTime{full.createdAt.value.value()}, .paused = true};
    ScheduleState stateRead;
    REQUIRE_FALSE(glz::read_json(stateRead, morph::json::write(state).value()));
    CHECK(stateRead.id == state.id);
    CHECK(stateRead.last == state.last);
    CHECK(stateRead.paused);
}

TEST_CASE("jobs: which states have ended", "[jobs]") {
    CHECK_FALSE(morph::jobs::hasEnded(JobState::Queued));
    CHECK_FALSE(morph::jobs::hasEnded(JobState::Running));
    CHECK_FALSE(morph::jobs::hasEnded(JobState::Paused));
    CHECK(morph::jobs::hasEnded(JobState::Succeeded));
    CHECK(morph::jobs::hasEnded(JobState::Failed));
    CHECK(morph::jobs::hasEnded(JobState::Cancelled));
    CHECK_FALSE(morph::jobs::hasEnded(static_cast<JobState>(6)));
}

TEST_CASE("MemoryJobStore keeps every rule of a job store", "[jobs][conformance]") {
    for (auto const& line : jobStoreConformance([] { return std::make_shared<MemoryJobStore>(); })) {
        FAIL_CHECK(line);
    }
    SUCCEED();
}

TEST_CASE("MemoryJobStore: two stores share nothing", "[jobs]") {
    MemoryJobStore first;
    MemoryJobStore second;
    auto const job = prepare<JobsExportModel>(JobsMail{}, {.principal = "ann"});
    CHECK(first.insert(job) == job.id);
    CHECK_FALSE(second.find(job.id));
}

namespace {

/// What a `FaultyStore` gets wrong. Each is a mistake a store over a database could make.
enum class Fault : std::uint8_t {
    LosesMetadata,
    SaveInserts,
    OverwritesOnInsert,
    KeyAcrossPrincipals,
    ReadyTooLate,
    ForgetsRunning,
    PausedLeavesLane,
    WaitsForEnded,
    LimitsTheCount,
    RunsUnknownStates,
    KeepsFirstSchedule,
    LosesInserts,
};

/// A store that keeps every rule but one.
class FaultyStore final : public IJobStore {
public:
    explicit FaultyStore(Fault fault) : _fault{fault} {}

    std::string insert(JobRecord const& job) override {
        auto row = job;
        if (_fault == Fault::LosesMetadata) {
            row.metadata.clear();
        }
        if (_fault == Fault::OverwritesOnInsert && _store.find(job.id)) {
            _store.save(job);
            return job.id;
        }
        if (_fault == Fault::KeyAcrossPrincipals && !job.dedupKey.empty()) {
            for (auto const& other : _store.list({})) {
                if (other.dedupKey == job.dedupKey) {
                    return other.id;
                }
            }
        }
        auto stored = _store.insert(row);
        return _fault == Fault::LosesInserts ? job.id : stored;
    }
    std::optional<JobRecord> find(std::string_view jobId) override { return _store.find(jobId); }
    void save(JobRecord const& job) override {
        if (_fault == Fault::SaveInserts && !_store.find(job.id)) {
            static_cast<void>(_store.insert(job));
        }
        _store.save(job);
    }
    std::vector<JobRecord> due(DateTime now, std::span<std::string const> running, std::size_t limit) override {
        if (_fault == Fault::ReadyTooLate) {
            return _store.due(DateTime{now.value - 1ms}, running, limit);
        }
        if (_fault == Fault::ForgetsRunning) {
            return _store.due(now, {}, limit);
        }
        MemoryJobStore changed;
        for (auto row : _store.list({})) {
            if (_fault == Fault::PausedLeavesLane && row.state == JobState::Paused) {
                row.lane.clear();
            }
            if (_fault == Fault::RunsUnknownStates && row.state > JobState::Cancelled) {
                row.state = JobState::Queued;
            }
            static_cast<void>(changed.insert(row));
        }
        return changed.due(now, running, limit);
    }
    std::optional<DateTime> nextReady(DateTime now) override {
        if (_fault != Fault::WaitsForEnded) {
            return _store.nextReady(now);
        }
        std::optional<DateTime> next;
        for (auto const& row : _store.list({})) {
            if (row.readyAt > now && (!next || row.readyAt < *next)) {
                next = row.readyAt.value;
            }
        }
        return next;
    }
    std::vector<JobRecord> list(JobQuery const& query) override { return _store.list(query); }
    std::size_t count(JobQuery const& query) override {
        return _fault == Fault::LimitsTheCount ? _store.list(query).size() : _store.count(query);
    }
    void remove(std::string_view jobId) override { _store.remove(jobId); }
    std::vector<ScheduleState> schedules() override { return _store.schedules(); }
    void saveSchedule(ScheduleState const& state) override {
        if (_fault == Fault::KeepsFirstSchedule &&
            std::ranges::contains(_store.schedules(), state.id, &ScheduleState::id)) {
            return;
        }
        _store.saveSchedule(state);
    }

private:
    Fault _fault;
    MemoryJobStore _store;
};

}  // namespace

// The suite's own negative controls: a store that breaks one rule is told so, under that rule's name.
TEST_CASE("jobStoreConformance names the rule a store breaks", "[jobs][conformance]") {
    struct Broken {
        Fault fault;
        std::string_view line;
    };
    auto const broken = std::to_array<Broken>({
        {.fault = Fault::LosesMetadata,
         .line = "round trip: a row with every member set comes back as it was inserted"},
        {.fault = Fault::SaveInserts, .line = "rows: saving a row that is not there stores nothing"},
        {.fault = Fault::OverwritesOnInsert, .line = "rows: an insert with the id of another row throws"},
        {.fault = Fault::KeyAcrossPrincipals, .line = "dedupKey: two principals may use the same key"},
        {.fault = Fault::ReadyTooLate, .line = "due: a job may take a step at its readyAt"},
        {.fault = Fault::ForgetsRunning, .line = "due: a job a step of which runs is not given"},
        {.fault = Fault::PausedLeavesLane, .line = "lanes: a job paused after it began holds its lane"},
        {.fault = Fault::WaitsForEnded, .line = "nextReady: the earliest of the jobs that go on by themselves"},
        {.fault = Fault::LimitsTheCount, .line = "queries: a count does not stop at the limit"},
        {.fault = Fault::RunsUnknownStates,
         .line = "unknown state: a job in a state this build does not know takes no step"},
        {.fault = Fault::KeepsFirstSchedule, .line = "schedules: a schedule comes back as it was last saved"},
        {.fault = Fault::LosesInserts, .line = "concurrent inserts: every insert of a key answers with the same row"},
    });
    for (auto const& [fault, line] : broken) {
        INFO(line);
        auto const lines = jobStoreConformance([fault] { return std::make_shared<FaultyStore>(fault); });
        CHECK(std::ranges::any_of(lines, [line](std::string const& found) { return found.starts_with(line); }));
    }
}

TEST_CASE("jobStoreConformance reports a store that throws and goes on", "[jobs][conformance]") {
    class Throwing final : public IJobStore {
    public:
        std::string insert(JobRecord const& /*job*/) override { throw std::runtime_error{"disk full"}; }
        std::optional<JobRecord> find(std::string_view /*jobId*/) override { return std::nullopt; }
        void save(JobRecord const& /*job*/) override { throw std::runtime_error{"disk full"}; }
        std::vector<JobRecord> due(DateTime /*now*/, std::span<std::string const> /*running*/,
                                   std::size_t /*limit*/) override {
            return {};
        }
        std::optional<DateTime> nextReady(DateTime /*now*/) override { return std::nullopt; }
        std::vector<JobRecord> list(JobQuery const& /*query*/) override { return {}; }
        std::size_t count(JobQuery const& /*query*/) override { return 0; }
        void remove(std::string_view /*jobId*/) override {}
        std::vector<ScheduleState> schedules() override { throw std::runtime_error{"disk full"}; }
        void saveSchedule(ScheduleState const& /*state*/) override {}
    };
    auto const lines = jobStoreConformance([] { return std::make_shared<Throwing>(); });
    CHECK(std::ranges::contains(lines, std::string{"round trip: the store threw: disk full"}));
    CHECK(std::ranges::contains(lines, std::string{"schedules: the store threw: disk full"}));
}
