// SPDX-License-Identifier: Apache-2.0
//
// Schedules (docs/spec/core/jobs.md): when a trigger occurs, and what a backend queues for it. Time is injected.

#include <algorithm>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/remote.hpp>
#include <morph/jobs/job.hpp>
#include <morph/jobs/job_store.hpp>
#include <morph/jobs/jobs_config.hpp>
#include <morph/jobs/jobs_control.hpp>
#include <morph/jobs/schedule.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "jobs_support.hpp"
#include "test_support.hpp"

using namespace std::chrono_literals;
using jobs_test::Control;
using jobs_test::Local;
using jobs_test::Process;
using jobs_test::Remote;
using jobs_test::Rows;
using morph::jobs::Daily;
using morph::jobs::Every;
using morph::jobs::IZoneRules;
using morph::jobs::JobRecord;
using morph::jobs::JobsConfig;
using morph::jobs::JobState;
using morph::jobs::LastDay;
using morph::jobs::Missed;
using morph::jobs::Monthly;
using morph::jobs::Overlap;
using morph::jobs::Schedule;
using morph::jobs::ScheduleStatus;
using morph::jobs::systemZones;
using morph::jobs::Trigger;
using morph::jobs::Weekly;
using morph::jobs::ZoneTime;
using morph::jobs::detail::lastOccurrence;
using morph::jobs::detail::nextOccurrence;
using morph::time::DateTime;

// File-scope, not anonymous-namespaced: glaze's reflection of an action needs a type with linkage.
// NOLINTBEGIN(misc-use-internal-linkage)
struct ScheduledWork {
    std::string name;
};
struct ScheduledDone {
    int rows = 0;
};
struct ScheduledModel {
    ScheduledDone execute(ScheduledWork const& action);
};
// NOLINTEND(misc-use-internal-linkage)

template <>
struct morph::model::ModelFacts<ScheduledModel> {
    static constexpr bool stateless = true;
};
BRIDGE_REGISTER_MODEL(ScheduledModel, "Scheduled_Model")
BRIDGE_REGISTER_ACTION(ScheduledModel, ScheduledWork, "Scheduled_Work")
BRIDGE_REGISTER_JOB(ScheduledModel, ScheduledWork, (morph::jobs::JobOptions{.repeat = morph::jobs::Repeat{}}))

namespace {

std::function<void()>& duringWork() {
    static std::function<void()> work;
    return work;
}

DateTime at(std::string_view text) {
    auto const instant = DateTime::fromIso8601(text);
    REQUIRE(instant);
    return *instant;
}

std::string next(Trigger const& trigger, std::string_view after, IZoneRules const& zones = *systemZones()) {
    return nextOccurrence(trigger, at(after), zones).toIso8601();
}

/// Zones whose rules are written here, so that every platform is held to the same instants. A zone has one summer
/// time a year, given by its two instants in 2027.
class TableZones final : public IZoneRules {
public:
    struct Zone {
        std::chrono::hours standard;
        std::chrono::hours summer;
        std::string_view begins;
        std::string_view ends;
    };
    [[nodiscard]] bool knows(std::string_view zone) const override { return zones().contains(zone); }
    [[nodiscard]] ZoneTime resolve(std::string_view zone, std::chrono::local_seconds local) const override {
        auto const& rules = zones().at(std::string{zone});
        auto const begins = std::chrono::floor<std::chrono::seconds>(at(rules.begins).value);
        auto const ends = std::chrono::floor<std::chrono::seconds>(at(rules.ends).value);
        // In the south, summer spans the new year.
        auto const isSummer = [&](std::chrono::sys_seconds instant) {
            return begins < ends ? instant >= begins && instant < ends : instant >= begins || instant < ends;
        };
        std::chrono::sys_seconds const plain{local.time_since_epoch()};
        auto const asSummer = plain - rules.summer;
        auto const asStandard = plain - rules.standard;
        bool const summer = isSummer(asSummer);
        bool const standard = !isSummer(asStandard);
        if (summer && standard) {
            return {.kind = ZoneTime::Kind::Repeated, .first = asSummer, .second = asStandard};
        }
        if (!summer && !standard) {
            return {.kind = ZoneTime::Kind::Skipped, .first = begins, .second = begins};
        }
        auto const instant = summer ? asSummer : asStandard;
        return {.first = instant, .second = instant};
    }

private:
    static std::map<std::string, Zone, std::less<>> const& zones() {
        static std::map<std::string, Zone, std::less<>> const table{
            {"Europe/Berlin",
             {.standard = 1h, .summer = 2h, .begins = "2027-03-28T01:00:00.000Z", .ends = "2027-10-31T01:00:00.000Z"}},
            {"Australia/Sydney",
             {.standard = 10h,
              .summer = 11h,
              .begins = "2027-10-02T16:00:00.000Z",
              .ends = "2027-04-03T16:00:00.000Z"}},
        };
        return table;
    }
};

Schedule work(std::string const& scheduleId, Trigger const& trigger) {
    return morph::jobs::schedule<ScheduledModel>(scheduleId, trigger, "system:clock", ScheduledWork{.name = "w"});
}

/// The rows, and nothing done during a job.
struct Rig : Rows {
    Rig() {
        duringWork() = nullptr;
        // On the hour, so that an hourly schedule is new exactly at an occurrence.
        now = at("2027-03-01T08:00:00.000Z");
    }
    [[nodiscard]] std::vector<JobRecord> all() const { return rows->list({.oldestFirst = true}); }
    [[nodiscard]] std::vector<std::string> keys() const {
        std::vector<std::string> out;
        for (auto const& job : all()) {
            out.push_back(job.dedupKey);
        }
        return out;
    }
};

auto with(Schedule schedule) {
    return [schedule = std::move(schedule)](JobsConfig& jobs, auto&) { jobs.schedules = {schedule}; };
}

using Keys = std::vector<std::string>;

}  // namespace

ScheduledDone ScheduledModel::execute(ScheduledWork const& /*action*/) {
    if (duringWork()) {
        duringWork()();
    }
    return {.rows = 1};
}

TEST_CASE("jobs schedule: Every occurs at multiples of its period since the epoch", "[jobs][schedule]") {
    CHECK(next(Every{15min}, "2027-03-01T08:07:00.000Z") == "2027-03-01T08:15:00.000Z");
    // Strictly after.
    CHECK(next(Every{15min}, "2027-03-01T08:15:00.000Z") == "2027-03-01T08:30:00.000Z");
    CHECK(next(Every{15min}, "2027-03-01T08:14:59.999Z") == "2027-03-01T08:15:00.000Z");
    CHECK(next(Every{1h}, "1969-12-31T22:30:00.000Z") == "1969-12-31T23:00:00.000Z");
    CHECK(next(Every{1h}, "1969-12-31T23:00:00.000Z") == "1970-01-01T00:00:00.000Z");
}

TEST_CASE("jobs schedule: calendar triggers occur on their days", "[jobs][schedule]") {
    CHECK(next(Daily{.at = {.hour = 0, .minute = 5}, .zone = "UTC"}, "2027-03-01T00:04:59.999Z") ==
          "2027-03-01T00:05:00.000Z");
    CHECK(next(Daily{.at = {.hour = 0, .minute = 5}, .zone = "UTC"}, "2027-03-01T00:05:00.000Z") ==
          "2027-03-02T00:05:00.000Z");
    // 1 March 2027 is a Monday.
    Weekly const weekly{.days = {std::chrono::Friday, std::chrono::Tuesday}, .at = {.hour = 9}, .zone = "UTC"};
    CHECK(next(weekly, "2027-03-01T10:00:00.000Z") == "2027-03-02T09:00:00.000Z");
    CHECK(next(weekly, "2027-03-02T09:00:00.000Z") == "2027-03-05T09:00:00.000Z");
    CHECK(next(weekly, "2027-03-05T09:00:00.000Z") == "2027-03-09T09:00:00.000Z");
    CHECK(next(Monthly{.day = 28, .at = {}, .zone = "UTC"}, "2027-02-28T00:00:00.000Z") == "2027-03-28T00:00:00.000Z");
    CHECK(next(Monthly{.day = LastDay{}, .at = {}, .zone = "UTC"}, "2028-02-01T00:00:00.000Z") ==
          "2028-02-29T00:00:00.000Z");
    CHECK(next(Monthly{.day = LastDay{}, .at = {}, .zone = "UTC"}, "2027-07-31T00:00:00.000Z") ==
          "2027-08-31T00:00:00.000Z");
}

TEST_CASE("jobs schedule: a time the clock skips or repeats occurs once", "[jobs][schedule]") {
    std::vector<std::shared_ptr<IZoneRules const>> rules{std::make_shared<TableZones const>()};
    if (systemZones()->knows("Europe/Berlin") && systemZones()->knows("Australia/Sydney")) {
        // The platform's own rules give the same instants.
        rules.push_back(systemZones());
    }
    for (auto const& zones : rules) {
        Daily const berlin{.at = {.hour = 2, .minute = 30}, .zone = "Europe/Berlin"};
        CHECK(next(berlin, "2027-03-27T12:00:00.000Z", *zones) == "2027-03-28T01:00:00.000Z");
        CHECK(next(berlin, "2027-03-28T01:00:00.000Z", *zones) == "2027-03-29T00:30:00.000Z");
        CHECK(next(berlin, "2027-10-30T12:00:00.000Z", *zones) == "2027-10-31T00:30:00.000Z");
        CHECK(next(berlin, "2027-10-31T00:30:00.000Z", *zones) == "2027-11-01T01:30:00.000Z");
        Daily const sydney{.at = {.hour = 2, .minute = 30}, .zone = "Australia/Sydney"};
        CHECK(next(sydney, "2027-10-02T00:00:00.000Z", *zones) == "2027-10-02T16:00:00.000Z");
        CHECK(next(sydney, "2027-10-02T16:00:00.000Z", *zones) == "2027-10-03T15:30:00.000Z");
        CHECK(next(sydney, "2027-04-03T00:00:00.000Z", *zones) == "2027-04-03T15:30:00.000Z");
        CHECK(next(sydney, "2027-04-03T15:30:00.000Z", *zones) == "2027-04-04T16:30:00.000Z");

        // Over the year, one a day.
        for (auto const& daily : {berlin, sydney}) {
            std::size_t count = 0;
            auto const end = at("2027-12-31T12:00:00.000Z");
            for (auto instant = nextOccurrence(daily, at("2026-12-31T12:00:00.000Z"), *zones); instant <= end;
                 instant = nextOccurrence(daily, instant, *zones)) {
                ++count;
            }
            CHECK(count == 365);
        }
    }
}

TEST_CASE("jobs schedule: the last occurrence of a span is found without walking it", "[jobs][schedule]") {
    auto const last = [](Trigger const& trigger, std::string_view after, std::string_view until) {
        auto const found = lastOccurrence(trigger, at(after), at(until), *systemZones());
        return found ? found->toIso8601() : std::string{"none"};
    };
    CHECK(last(Every{1s}, "1970-01-01T00:00:00.000Z", "2027-03-01T08:00:00.500Z") == "2027-03-01T08:00:00.000Z");
    CHECK(last(Every{1h}, "2027-03-01T08:00:00.000Z", "2027-03-01T08:59:59.999Z") == "none");
    CHECK(last(Every{1h}, "2027-03-01T08:00:00.000Z", "2027-03-01T09:00:00.000Z") == "2027-03-01T09:00:00.000Z");
    Monthly const monthly{.day = 1, .at = {}, .zone = "UTC"};
    CHECK(last(monthly, "2020-01-01T00:00:00.000Z", "2027-01-31T23:59:00.000Z") == "2027-01-01T00:00:00.000Z");
    CHECK(last(monthly, "2027-01-01T00:00:00.000Z", "2027-01-31T23:59:00.000Z") == "none");
    CHECK(last(monthly, "2026-12-15T00:00:00.000Z", "2027-01-01T00:00:00.000Z") == "2027-01-01T00:00:00.000Z");
}

TEMPLATE_TEST_CASE("jobs schedule: a new schedule starts from now and queues one job per occurrence",
                   "[jobs][schedule]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig, with(work("hourly", Every{1h}))};
    process.run();
    CHECK(rig.all().empty());
    rig.pass(1h - 1ms);
    process.run();
    CHECK(rig.all().empty());
    rig.pass(1ms);
    process.run();
    process.run();
    REQUIRE(rig.all().size() == 1);
    auto const job = rig.all().front();
    CHECK(job.dedupKey == "schedule:hourly@2027-03-01T09:00:00.000Z");
    CHECK(job.schedule == "hourly");
    CHECK(job.principal == "system:clock");
    CHECK(job.state == JobState::Succeeded);
    CHECK(job.createdAt == rig.now);
    rig.pass(1h);
    process.run();
    CHECK(rig.all().size() == 2);
}

TEST_CASE("jobs schedule: a job is created at the backend's time", "[jobs][schedule]") {
    auto const now = at("2040-01-01T00:00:00.000Z");
    auto const job = morph::jobs::detail::scheduledRow(work("w", Every{.period = 1h}), now);
    CHECK(job.createdAt == now);
    CHECK(job.readyAt == now);
}

TEMPLATE_TEST_CASE("jobs schedule: missed occurrences are one job, or none", "[jobs][schedule]", Local, Remote) {
    Rig rig;
    auto schedule = work("hourly", Every{1h});
    {
        Process<TestType>{rig, with(schedule)}.run();
    }
    SECTION("RunOnce queues one for three") {
        rig.pass(3h + 5min);
        Process<TestType> process{rig, with(schedule)};
        process.run();
        CHECK(rig.keys() == Keys{"schedule:hourly@2027-03-01T11:00:00.000Z"});
        rig.pass(55min);
        process.run();
        CHECK(rig.keys().size() == 2);
    }
    SECTION("Skip queues none and goes on with the next") {
        schedule.missed = Missed::Skip;
        rig.pass(3h + 5min);
        Process<TestType> process{rig, with(schedule)};
        process.run();
        CHECK(rig.keys().empty());
        // It is spent, so the runner does not wake for it again.
        CHECK(rig.rows->schedules().front().last == at("2027-03-01T11:00:00.000Z"));
        rig.pass(55min);
        process.run();
        CHECK(rig.keys() == Keys{"schedule:hourly@2027-03-01T12:00:00.000Z"});
    }
    SECTION("60 s late is not missed") {
        schedule.missed = Missed::Skip;
        rig.pass(1h + 60s);
        Process<TestType>{rig, with(schedule)}.run();
        CHECK(rig.keys().size() == 1);
    }
    SECTION("60.001 s late is") {
        schedule.missed = Missed::Skip;
        rig.pass(1h + 60s + 1ms);
        Process<TestType>{rig, with(schedule)}.run();
        CHECK(rig.keys().empty());
    }
}

TEMPLATE_TEST_CASE("jobs schedule: an occurrence is queued once over a crash and a clock set back", "[jobs][schedule]",
                   Local, Remote) {
    Rig rig;
    auto const schedule = work("hourly", Every{1h});
    {
        Process<TestType>{rig, with(schedule)}.run();
    }
    rig.pass(1h);
    SECTION("the process ends between the job and the schedule's state") {
        {
            Process<TestType> process{rig, with(schedule)};
            process.runTo([&] {
                // Everything after the insert is lost.
                if (!rig.rows->list({}).empty()) {
                    process.store->cut();
                    return true;
                }
                return false;
            });
            process.end();
        }
        // Its state may be stored or not; both must give one job.
        rig.rows->saveSchedule({.id = "hourly", .last = at("2027-03-01T08:00:00.000Z")});
        Process<TestType> process{rig, with(schedule)};
        process.run();
        CHECK(rig.keys().size() == 1);
    }
    SECTION("the clock is set back over it") {
        Process<TestType> process{rig, with(schedule)};
        process.run();
        rig.pass(-30min);
        process.run();
        rig.pass(30min);
        process.run();
        CHECK(rig.keys().size() == 1);
    }
}

TEMPLATE_TEST_CASE("jobs schedule: a schedule does not overlap itself", "[jobs][schedule]", Local, Remote) {
    Rig rig;
    auto schedule = work("hourly", Every{1h});
    // The first job fails its attempts for a while, so it is unfinished at the next occurrences.
    duringWork() = [] { throw std::runtime_error{"busy"}; };
    SECTION("Skip queues none, and the occurrences are spent") {
        Process<TestType> process{rig, with(schedule)};
        process.run();
        rig.pass(1h);
        process.run();
        REQUIRE(rig.all().size() == 1);
        // Its next attempt is far away.
        auto waiting = rig.all().front();
        waiting.readyAt = DateTime{rig.now.value + 150min};
        rig.rows->save(waiting);
        rig.pass(1h);
        process.run();
        rig.pass(1h);
        process.run();
        CHECK(rig.all().size() == 1);
        duringWork() = nullptr;
        rig.pass(30min);
        process.run();
        CHECK(rig.all().front().state == JobState::Succeeded);
        CHECK(rig.all().size() == 1);
    }
    SECTION("QueueOne queues one for two") {
        schedule.overlap = Overlap::QueueOne;
        Process<TestType> process{rig, with(schedule)};
        process.run();
        rig.pass(1h);
        process.run();
        auto waiting = rig.all().front();
        waiting.readyAt = DateTime{rig.now.value + 150min};
        rig.rows->save(waiting);
        rig.pass(1h);
        process.run();
        rig.pass(1h);
        process.run();
        REQUIRE(rig.all().size() == 2);
        CHECK(rig.all().back().state == JobState::Queued);
        duringWork() = nullptr;
        rig.pass(30min);
        process.run();
        CHECK(rig.rows->count({.states = std::vector{JobState::Succeeded}}) == 2);
    }
}

namespace {
/// Asks a schedule verb and runs until the answer.
template <typename Backend, typename Ask>
std::expected<std::vector<ScheduleStatus>, std::string> askSchedules(Process<Backend>& process, Ask const& ask) {
    std::optional<std::expected<std::vector<ScheduleStatus>, std::string>> answer;
    ask(process.jobs(), [&](std::expected<std::vector<ScheduleStatus>, std::exception_ptr> found) {
        if (found) {
            answer = std::move(*found);
            return;
        }
        try {
            std::rethrow_exception(found.error());
        } catch (morph::model::ActionRefusal const& refusal) {
            answer = std::unexpected(refusal.code());
        } catch (std::exception const& error) {
            answer = std::unexpected(std::string{error.what()});
        }
    });
    process.pool.runAll();
    REQUIRE(answer);
    return *answer;
}
}  // namespace

TEMPLATE_TEST_CASE("jobs schedule: pause, resume and run now", "[jobs][schedule]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig, with(work("hourly", Every{1h}))};
    process.run();
    auto const list = [](Control const& jobs, auto answer) { jobs.schedules(answer); };
    auto const listed = askSchedules(process, list);
    REQUIRE(listed);
    REQUIRE(listed->size() == 1);
    CHECK(listed->front().id == "hourly");
    CHECK(listed->front().actionType == "Scheduled_Work");
    CHECK(listed->front().principal == "system:clock");
    CHECK(listed->front().next == at("2027-03-01T09:00:00.000Z"));

    auto const paused =
        askSchedules(process, [](Control const& jobs, auto answer) { jobs.pauseSchedule("hourly", answer); });
    REQUIRE(paused);
    CHECK(paused->front().paused);
    CHECK_FALSE(paused->front().next.hasValue());
    rig.pass(2h + 30min);
    process.run();
    CHECK(rig.all().empty());

    std::vector<std::string> codes;
    auto const runNow = [&](std::string const& scheduleId) {
        process.jobs().runSchedule(scheduleId, "ada", [&](auto const& job) {
            if (job) {
                codes.push_back(job->startedBy);
                return;
            }
            try {
                std::rethrow_exception(job.error());
            } catch (morph::model::ActionRefusal const& refusal) {
                codes.push_back(refusal.code());
            }
        });
    };
    // Paused or not, it runs when asked; the second is refused while the first is unfinished.
    runNow("hourly");
    runNow("hourly");
    runNow("daily");
    process.run();
    CHECK(codes == Keys{"ada", "morph.jobs.alreadyRunning", "morph.jobs.notFound"});
    REQUIRE(rig.all().size() == 1);
    CHECK(rig.all().front().principal == "system:clock");
    CHECK(rig.all().front().dedupKey.empty());

    auto const resumed =
        askSchedules(process, [](Control const& jobs, auto answer) { jobs.resumeSchedule("hourly", answer); });
    REQUIRE(resumed);
    CHECK(resumed->front().next == at("2027-03-01T11:00:00.000Z"));
    process.run();
    // What fell in the pause is not missed.
    CHECK(rig.all().size() == 1);
    rig.pass(30min);
    process.run();
    CHECK(rig.all().size() == 2);

    auto const unknown =
        askSchedules(process, [](Control const& jobs, auto answer) { jobs.pauseSchedule("daily", answer); });
    CHECK(unknown.error() == "morph.jobs.notFound");
}

TEMPLATE_TEST_CASE("jobs schedule: a schedule keeps its state while it is not declared", "[jobs][schedule]", Local,
                   Remote) {
    Rig rig;
    {
        Process<TestType>{rig, with(work("hourly", Every{1h}))}.run();
    }
    rig.pass(2h);
    {
        Process<TestType>{rig}.run();
    }
    CHECK(rig.all().empty());
    // Declared again with another trigger, it goes on from its last occurrence.
    Process<TestType> process{rig, with(work("hourly", Every{30min}))};
    process.run();
    // The one at 10:00 finds the job of the missed one unfinished and is spent.
    CHECK(rig.keys() == Keys{"schedule:hourly@2027-03-01T09:30:00.000Z"});
}

TEMPLATE_TEST_CASE("jobs schedule: nothing is queued after the backend shut down", "[jobs][schedule]", Remote) {
    Rig rig;
    Process<TestType> process{rig, with(work("hourly", Every{1h}))};
    process.run();
    process.server->beginShutdown();
    rig.pass(1h);
    process.run();
    CHECK(rig.all().empty());
}

TEMPLATE_TEST_CASE("jobs schedule: a store or a zone that throws loses no occurrence", "[jobs][schedule]", Local,
                   Remote) {
    struct FailingZones final : IZoneRules {
        [[nodiscard]] bool knows(std::string_view /*zone*/) const override { return true; }
        [[nodiscard]] ZoneTime resolve(std::string_view zone, std::chrono::local_seconds local) const override {
            if (fail) {
                throw std::runtime_error{"no rules today"};
            }
            return systemZones()->resolve(zone, local);
        }
        bool fail = false;
    };
    Rig rig;
    auto const zones = std::make_shared<FailingZones>();
    Process<TestType> process{rig, [&](JobsConfig& jobs, auto&) {
                                  jobs.zones = zones;
                                  jobs.schedules = {work("daily", Daily{.at = {.hour = 9}, .zone = "UTC"}),
                                                    work("hourly", Every{1h})};
                              }};
    process.run();
    rig.pass(1h);
    SECTION("the zone: the other schedule goes on") {
        zones->fail = true;
        process.run();
        CHECK(rig.keys() == Keys{"schedule:hourly@2027-03-01T09:00:00.000Z"});
        zones->fail = false;
    }
    SECTION("the store, at the insert") {
        process.store->before = [fail = true](std::string_view call, JobRecord const*) mutable {
            if (call == "insert" && std::exchange(fail, false)) {
                throw std::runtime_error{"database is locked"};
            }
        };
        process.run();
    }
    SECTION("the store, at the state") {
        process.store->before = [fail = true](std::string_view call, JobRecord const*) mutable {
            if (call == "saveSchedule" && std::exchange(fail, false)) {
                throw std::runtime_error{"database is locked"};
            }
        };
        process.run();
    }
    process.run();
    auto keys = rig.keys();
    std::ranges::sort(keys);
    CHECK(keys == Keys{"schedule:daily@2027-03-01T09:00:00.000Z", "schedule:hourly@2027-03-01T09:00:00.000Z"});
}

TEMPLATE_TEST_CASE("jobs schedule: a schedule out of its range is refused by name", "[jobs][schedule]", Local,
                   Remote) {
    Rig rig;
    auto const refusal = [&](std::vector<Schedule> const& schedules) {
        try {
            Process<TestType> const process{rig, [&](JobsConfig& jobs, auto&) { jobs.schedules = schedules; }};
        } catch (std::invalid_argument const& error) {
            return std::string{error.what()};
        }
        return std::string{};
    };
    auto const trigger = [&](Trigger const& when) { return refusal({work("the-one", when)}); };
    CHECK(trigger(Every{1s}).empty());
    CHECK(trigger(Every{999h * 0}).contains("the-one"));
    CHECK(trigger(Every{std::chrono::days{366}}).empty());
    CHECK(trigger(Every{std::chrono::days{366} + 1s}).contains("period"));
    CHECK(trigger(Daily{.at = {.hour = 23, .minute = 59}, .zone = "UTC"}).empty());
    CHECK(trigger(Daily{.at = {.hour = 24}, .zone = "UTC"}).contains("23:59"));
    CHECK(trigger(Daily{.at = {.hour = -1}, .zone = "UTC"}).contains("23:59"));
    CHECK(trigger(Daily{.at = {.minute = 60}, .zone = "UTC"}).contains("23:59"));
    CHECK(trigger(Daily{.at = {.minute = -1}, .zone = "UTC"}).contains("23:59"));
    CHECK(trigger(Daily{.at = {}, .zone = "Middle/Earth"}).contains("Middle/Earth"));
    CHECK(trigger(Daily{.at = {}, .zone = ""}).contains("zone"));
    CHECK(trigger(Weekly{.days = {}, .at = {}, .zone = "UTC"}).contains("weekday"));
    CHECK(trigger(Weekly{.days = {std::chrono::Monday, std::chrono::Monday}, .at = {}, .zone = "UTC"})
              .contains("weekday"));
    CHECK(trigger(Weekly{.days = {std::chrono::weekday{9}}, .at = {}, .zone = "UTC"}).contains("weekday"));
    CHECK(trigger(Monthly{.day = 0, .at = {}, .zone = "UTC"}).contains("LastDay"));
    CHECK(trigger(Monthly{.day = 28, .at = {}, .zone = "UTC"}).empty());
    CHECK(trigger(Monthly{.day = 29, .at = {}, .zone = "UTC"}).contains("LastDay"));

    CHECK(refusal({work("", Every{1h})}).contains("id"));
    CHECK(refusal({work(std::string(128, 'x'), Every{1h})}).empty());
    CHECK(refusal({work(std::string(129, 'x'), Every{1h})}).contains("128"));
    CHECK(refusal({work("a", Every{1h}), work("a", Every{2h})}).contains("twice"));
    auto nobody = work("a", Every{1h});
    nobody.principal.clear();
    CHECK(refusal({nobody}).contains("principal"));
    auto unknown = work("a", Every{1h});
    unknown.actionType = "Scheduled_Gone";
    CHECK(refusal({unknown}).contains("not registered"));
}
