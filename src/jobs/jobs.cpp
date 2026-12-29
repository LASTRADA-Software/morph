// SPDX-License-Identifier: Apache-2.0

#include "morph/jobs/jobs.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <core/async/Cancellation.hpp>
#include <core/async/Task.hpp>
#include <coroutine>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "morph/core/confirmation.hpp"
#include "morph/core/detail/procedure_host.hpp"
#include "morph/core/procedure.hpp"
#include "morph/jobs/detail/desk.hpp"
#include "morph/jobs/detail/runner.hpp"
#include "morph/session/session.hpp"

/// @file
/// The actions of `morph.Jobs`: who may see a job or change it, asked before the runner is.

namespace morph::jobs {

using ::core::async::Task;
using ::morph::model::ActionRefusal;

namespace {

using detail::Desk;
using detail::Runner;

/// @brief Awaits one answer of the runner or the desk. A stop ends the wait; the answer is then dropped.
template <typename T>
class Asked {
public:
    using Answer = std::function<void(std::expected<T, std::exception_ptr>)>;

    /// @param ask Asks; the answer may come at once or later, on any thread.
    explicit Asked(std::function<void(Answer)> ask) : _ask{std::move(ask)} {}

    [[nodiscard]] bool await_ready() const noexcept { return false; }

    template <typename Promise>
    [[nodiscard]] bool await_suspend(std::coroutine_handle<Promise> awaiting) {
        if constexpr (requires {
                          { awaiting.promise().stopToken() } -> std::convertible_to<::core::async::StopToken>;
                      }) {
            if (::core::async::StopToken const token = awaiting.promise().stopToken(); token.stop_possible()) {
                _onStop.emplace(token, ::morph::procedure::detail::RejectOnStop<T>{_pending});
            }
        }
        auto const pending = _pending;
        _ask([pending](std::expected<T, std::exception_ptr> answer) {
            if (answer) {
                static_cast<void>(pending->resolve(std::move(*answer)));
            } else {
                static_cast<void>(pending->reject(std::move(answer.error())));
            }
        });
        return pending->park(awaiting);
    }

    // NOLINTNEXTLINE(modernize-use-nodiscard): an answer may be awaited only for its refusal.
    T await_resume() const { return _pending->take(); }

private:
    std::function<void(Answer)> _ask;
    std::shared_ptr<::morph::procedure::detail::Pending<T>> _pending =
        std::make_shared<::morph::procedure::detail::Pending<T>>();
    std::optional<::core::async::StopCallback<::morph::procedure::detail::RejectOnStop<T>>> _onStop;
};

/// @brief Who called the running action, and the jobs of its backend.
struct Caller {
    std::shared_ptr<Desk const> desk;
    std::shared_ptr<Runner> runner;
    ::morph::session::Context session;
};

/// @brief The caller of the action that starts in this call: read before the first `co_await`.
Caller currentCaller() {
    auto const host = ::morph::procedure::detail::currentHost();
    auto desk = host ? host->jobs() : nullptr;
    auto runner = desk ? desk->runner.lock() : nullptr;
    if (!runner) {
        throw ::morph::model::detail::RequestError{"this server runs no jobs"};
    }
    auto const* const session = ::morph::session::current();
    return {.desk = std::move(desk),
            .runner = std::move(runner),
            .session = session != nullptr ? *session : ::morph::session::Context{}};
}

[[noreturn]] void refuse(std::string code, std::string const& message) {
    throw ActionRefusal{std::move(code), {}, message};
}

[[noreturn]] void refuseUnknown() { refuse("morph.jobs.notFound", "there is no such job"); }

[[noreturn]] void refuseStranger() { refuse("morph.jobs.operatorOnly", "only an operator may do this"); }

/// @brief Those of @p kinds whose jobs the caller operates.
Asked<std::vector<JobKind>> operatedOf(Caller const& caller, std::vector<JobKind> kinds) {
    return Asked<std::vector<JobKind>>{[&caller, kinds = std::move(kinds)](Desk::Kinds answer) {
        if (caller.desk->operated) {
            caller.desk->operated(caller.session, kinds, std::move(answer));
        } else {
            answer(std::vector<JobKind>{});
        }
    }};
}

/// @brief Every kind of job this process registers.
std::vector<JobKind> everyKind() {
    std::vector<JobKind> kinds;
    for (auto const& entry : detail::registry().all()) {
        kinds.push_back({.modelType = entry.modelType, .actionType = entry.actionType});
    }
    return kinds;
}

bool includes(std::vector<JobKind> const& kinds, std::string_view model, std::string_view action) {
    return std::ranges::any_of(
        kinds, [&](JobKind const& kind) { return kind.modelType == model && kind.actionType == action; });
}

/// @brief @p job's own kind, when the caller operates it; else none.
Asked<std::vector<JobKind>> operatedOf(Caller const& caller, JobRecord const& job) {
    std::vector<JobKind> kinds;
    kinds.push_back({.modelType = job.modelType, .actionType = job.actionType});
    return operatedOf(caller, std::move(kinds));
}

Asked<JobRecord> acted(Caller const& caller, Runner::Verb verb, std::string const& jobId) {
    return Asked<JobRecord>{
        [&caller, verb, jobId](JobsControl::Answer answer) { caller.runner->act(verb, jobId, std::move(answer)); }};
}

/// @brief A job the caller may see.
struct Seen {
    JobRecord job;
    bool operated = false;
};

/// @brief The job, refused as one that does not exist unless the caller owns or operates it.
Task<Seen> seen(Caller caller, std::string jobId) {
    Seen found;
    found.job = co_await acted(caller, Runner::Verb::Find, jobId);
    auto const operated = co_await operatedOf(caller, found.job);
    found.operated = !operated.empty();
    if (!found.operated && found.job.principal != caller.session.principal) {
        refuseUnknown();
    }
    co_return found;
}

JobView viewOf(JobRecord job, Caller const& caller, bool operated) {
    constexpr std::array<std::string_view, 3> kRequests{"", "pause", "cancel"};
    auto const request = static_cast<std::size_t>(job.requested);
    if (job.file && job.principal != caller.session.principal) {
        job.file->ref.clear();
    }
    bool const waits = job.error.has_value() && !hasEnded(job.state);
    return {.id = std::move(job.id),
            .model = std::move(job.modelType),
            .action = std::move(job.actionType),
            .principal = std::move(job.principal),
            .startedBy = std::move(job.startedBy),
            .schedule = std::move(job.schedule),
            .state = std::string{stateName(job.state)},
            .requested = std::string{request < kRequests.size() ? kRequests.at(request) : std::string_view{}},
            .progress = std::move(job.progress),
            .attempt = job.attempt,
            .retryAt = waits ? job.readyAt : ::morph::time::Timestamp{},
            .mayHaveRun = job.mayHaveRun,
            .operated = operated,
            .createdAt = job.createdAt,
            .startedAt = job.startedAt,
            .finishedAt = job.finishedAt,
            .expiresAt = job.expiresAt,
            .error = std::move(job.error),
            .file = std::move(job.file)};
}

/// @brief Runs @p verb on a job the caller may see and, when @p operatorsOnly, operates.
Task<JobView> change(Caller caller, Runner::Verb verb, std::string jobId, bool operatorsOnly) {
    auto const found = co_await seen(caller, jobId);
    if (operatorsOnly && !found.operated) {
        refuseStranger();
    }
    auto job = co_await acted(caller, verb, jobId);
    co_return viewOf(std::move(job), caller, found.operated);
}

ScheduleView viewOf(ScheduleStatus status) {
    return {.id = std::move(status.id),
            .model = std::move(status.modelType),
            .action = std::move(status.actionType),
            .principal = std::move(status.principal),
            .paused = status.paused,
            .next = status.next};
}

using Schedules = std::vector<ScheduleStatus>;

/// @brief The schedules the caller operates. Refused to one who operates no kind of job at all.
Task<Schedules> operatedSchedules(Caller caller) {
    auto const kinds = co_await operatedOf(caller, everyKind());
    if (kinds.empty()) {
        refuseStranger();
    }
    auto all = co_await Asked<Schedules>{
        [&caller](JobsControl::ScheduleAnswer answer) { caller.runner->schedules(std::move(answer)); }};
    std::erase_if(all, [&](ScheduleStatus const& one) { return !includes(kinds, one.modelType, one.actionType); });
    co_return all;
}

/// @brief Refuses a schedule the caller does not operate as one that is not declared.
Task<void> requireSchedule(Caller caller, std::string scheduleId) {
    auto const mine = co_await operatedSchedules(caller);
    if (std::ranges::find(mine, scheduleId, &ScheduleStatus::id) == mine.end()) {
        refuse("morph.jobs.notFound", "there is no such schedule");
    }
}

Task<ScheduleView> setPaused(Caller caller, std::string scheduleId, bool paused) {
    co_await requireSchedule(caller, scheduleId);
    auto changed = co_await Asked<Schedules>{[&](JobsControl::ScheduleAnswer answer) {
        caller.runner->setSchedulePaused(scheduleId, paused, std::move(answer));
    }};
    co_return viewOf(std::move(changed.front()));
}

Task<JobView> startedJob(Caller caller, JobRecord job) {
    auto const stored =
        co_await Asked<JobRecord>{[&](JobsControl::Answer answer) { caller.runner->start(job, std::move(answer)); }};
    auto const operated = co_await operatedOf(caller, stored);
    co_return viewOf(stored, caller, !operated.empty());
}

}  // namespace

bool ListJobs::validate() const {
    constexpr std::array kStates{JobState::Queued,    JobState::Running, JobState::Paused,
                                 JobState::Succeeded, JobState::Failed,  JobState::Cancelled};
    bool const known = !state || std::ranges::find(kStates, *state, stateName) != kStates.end();
    return known && limit >= 1 && limit <= kMaxListed;
}

Task<JobView> detail::startJob(PreparedAction action) {
    auto caller = currentCaller();
    auto const* const entry = registry().find(action.modelType, action.actionType);
    action.lane = entry != nullptr ? entry->options.lane : Lane::Free;
    auto job = prepareRow(std::move(action),
                          {.principal = caller.session.principal, .anonymous = true, .locale = caller.session.locale});
    job.metadata = {caller.session.metadata.begin(), caller.session.metadata.end()};
    return startedJob(std::move(caller), std::move(job));
}

Task<JobList> Jobs::execute(ListJobs query) {
    auto const caller = currentCaller();
    auto const kinds = co_await operatedOf(caller, everyKind());
    JobQuery wanted{.before = std::move(query.before), .limit = static_cast<std::size_t>(query.limit) + 1};
    if (query.all) {
        if (kinds.empty()) {
            refuseStranger();
        }
        wanted.kinds = kinds;
    } else {
        wanted.principal = caller.session.principal;
    }
    if (query.state) {
        for (auto const state : {JobState::Queued, JobState::Running, JobState::Paused, JobState::Succeeded,
                                 JobState::Failed, JobState::Cancelled}) {
            if (stateName(state) == *query.state) {
                wanted.states = {state};
            }
        }
    }
    auto rows = co_await Asked<std::vector<JobRecord>>{
        [&](Runner::Rows answer) { caller.runner->list(wanted, std::move(answer)); }};
    JobList page;
    // One more was asked for than is wanted, to know whether another page follows.
    if (rows.size() == wanted.limit) {
        rows.pop_back();
        page.next = JobPosition{.createdAt = rows.back().createdAt.value.value_or(::morph::time::DateTime{}),
                                .id = rows.back().id};
    }
    for (auto& row : rows) {
        bool const operated = includes(kinds, row.modelType, row.actionType);
        page.jobs.push_back(viewOf(std::move(row), caller, operated));
    }
    co_return page;
}

Task<JobView> Jobs::execute(GetJob query) {
    auto const caller = currentCaller();
    auto found = co_await seen(caller, query.id);
    co_return viewOf(std::move(found.job), caller, found.operated);
}

Task<JobResult> Jobs::execute(GetJobResult query) {
    auto const caller = currentCaller();
    auto found = co_await seen(caller, query.id);
    if (!hasEnded(found.job.state)) {
        refuse("morph.jobs.unfinished", "the job has not ended");
    }
    if (found.job.state != JobState::Succeeded) {
        refuse("morph.jobs.noResult", "the job ended without a result");
    }
    co_return JobResult{.json = std::move(found.job.result)};
}

Task<JobView> Jobs::execute(CancelJob action) {
    return change(currentCaller(), Runner::Verb::Cancel, std::move(action.id), false);
}

Task<JobView> Jobs::execute(PauseJob action) {
    return change(currentCaller(), Runner::Verb::Pause, std::move(action.id), true);
}

Task<JobView> Jobs::execute(ResumeJob action) {
    return change(currentCaller(), Runner::Verb::Resume, std::move(action.id), true);
}

Task<JobView> Jobs::execute(RetryJob action) {
    auto const caller = currentCaller();
    auto const found = co_await seen(caller, action.id);
    bool confirmed = false;
    if (found.job.mayHaveRun) {
        if (::morph::model::askUser(detail::repeatQuestion(found.job)) != "repeat") {
            co_return viewOf(found.job, caller, found.operated);
        }
        confirmed = true;
    }
    auto job = co_await Asked<JobRecord>{
        [&](JobsControl::Answer answer) { caller.runner->retry(action.id, confirmed, std::move(answer)); }};
    co_return viewOf(std::move(job), caller, found.operated);
}

Task<JobView> Jobs::execute(DismissJob action) {
    return change(currentCaller(), Runner::Verb::Dismiss, std::move(action.id), false);
}

Task<ScheduleList> Jobs::execute(ListSchedules /*query*/) {
    auto const caller = currentCaller();
    ScheduleList list;
    auto mine = co_await operatedSchedules(caller);
    for (auto& status : mine) {
        list.schedules.push_back(viewOf(std::move(status)));
    }
    co_return list;
}

Task<JobView> Jobs::execute(RunScheduleNow action) {
    auto const caller = currentCaller();
    co_await requireSchedule(caller, action.id);
    auto job = co_await Asked<JobRecord>{[&](JobsControl::Answer answer) {
        caller.runner->runSchedule(action.id, caller.session.principal, std::move(answer));
    }};
    co_return viewOf(std::move(job), caller, true);
}

Task<ScheduleView> Jobs::execute(PauseSchedule action) {
    return setPaused(currentCaller(), std::move(action.id), true);
}

Task<ScheduleView> Jobs::execute(ResumeSchedule action) {
    return setPaused(currentCaller(), std::move(action.id), false);
}

}  // namespace morph::jobs
