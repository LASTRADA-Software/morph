// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>
#include <glaze/glaze.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../core/action_refusal.hpp"
#include "../core/async.hpp"
#include "../core/bridge.hpp"
#include "../core/detail/action_guard_core.hpp"
#include "../core/effects.hpp"
#include "../core/model.hpp"
#include "../core/records.hpp"
#include "../core/registry.hpp"
#include "../util/datetime.hpp"
#include "job.hpp"
#include "job_store.hpp"
#include "morph/export.hpp"
#include "schedule.hpp"

/// @file
/// @brief `morph::jobs::Jobs`, the model clients reach a server's jobs through, with its actions and their results.
///
/// A program that registers a job as `startable`, or whose clients follow jobs, includes it. Specified in
/// `docs/spec/core/jobs.md`, "Starting a job", "Following jobs" and "Who may do what".

namespace morph::jobs {

/// @brief A job state's name, as `JobView` and `ListJobs` have it: `queued`, `running`, `paused`, `succeeded`,
///        `failed` or `cancelled`.
/// @param state The state.
/// @return Its name; empty for a state this build does not know.
[[nodiscard]] constexpr std::string_view stateName(JobState state) noexcept {
    switch (state) {
        case JobState::Queued:
            return "queued";
        case JobState::Running:
            return "running";
        case JobState::Paused:
            return "paused";
        case JobState::Succeeded:
            return "succeeded";
        case JobState::Failed:
            return "failed";
        case JobState::Cancelled:
            return "cancelled";
        default:  // a number a newer build stored
            return {};
    }
}

/// @brief A job as a client sees it: the record `Morph_Job`.
struct JobView {
    /// @brief Names the job.
    std::string id;
    /// @brief The type id of the model its action runs on.
    std::string model;
    /// @brief The id of its action.
    std::string action;
    /// @brief Whom it belongs to and runs as.
    std::string principal;
    /// @brief Who asked for it, when that is not `principal`.
    std::string startedBy;
    /// @brief The schedule that queued it, or empty.
    std::string schedule;
    /// @brief Where it stands, as `stateName` says it.
    std::string state;
    /// @brief `pause` or `cancel` when that waits for the running step to end, else empty.
    std::string requested;
    /// @brief How far it is.
    Progress progress;
    /// @brief How often its current step was started.
    std::int32_t attempt = 0;
    /// @brief When a step that failed is tried again; empty when none waits for that.
    ::morph::time::Timestamp retryAt;
    /// @brief Whether it failed and its last step may have taken effect; `RetryJob` then asks before it repeats it.
    bool mayHaveRun = false;
    /// @brief Whether the caller operates it, and so may pause and resume it.
    bool operated = false;
    /// @brief When it was created.
    ::morph::time::Timestamp createdAt;
    /// @brief When its first step started.
    ::morph::time::Timestamp startedAt;
    /// @brief When it ended.
    ::morph::time::Timestamp finishedAt;
    /// @brief When it is removed.
    ::morph::time::Timestamp expiresAt;
    /// @brief Why it failed, or why its last attempt did.
    std::optional<JobError> error;
    /// @brief The file it left. Its `ref` is empty for a caller who is not the job's principal: a reference works for
    ///        one principal.
    std::optional<JobFile> file;
};

/// @brief A schedule as an operator sees it: the record `Morph_Schedule`.
struct ScheduleView {
    /// @brief Names the schedule.
    std::string id;
    /// @brief The type id of the model its action runs on.
    std::string model;
    /// @brief The id of its action.
    std::string action;
    /// @brief Whom its jobs belong to and run as.
    std::string principal;
    /// @brief Whether it is paused.
    bool paused = false;
    /// @brief When it next occurs; empty while it is paused.
    ::morph::time::Timestamp next;
};

/// @brief The most jobs one `ListJobs` answers.
inline constexpr std::int32_t kMaxListed = 100;

/// @brief The caller's jobs, or with `all` those of every action the caller operates; the newest first.
struct ListJobs {
    /// @brief Only those in this state, a `stateName`.
    std::optional<std::string> state;
    /// @brief Everyone's; refused to a caller who operates nothing.
    bool all = false;
    /// @brief Only those older than this one: `JobList::next` of the page before.
    std::optional<JobPosition> before;
    /// @brief How many at most: 1 to `kMaxListed`.
    std::int32_t limit = 50;

    /// @brief Whether `limit` is in its range and `state` names one.
    /// @return `true` when both hold.
    [[nodiscard]] MORPH_API bool validate() const;
};

/// @brief One page of jobs.
struct JobList {
    /// @brief The jobs.
    std::vector<JobView> jobs;
    /// @brief Where the next page starts; absent on the last.
    std::optional<JobPosition> next;
};

/// @brief One job.
struct GetJob {
    /// @brief Which.
    std::string id;
};

/// @brief What a job that succeeded returned.
struct GetJobResult {
    /// @brief Which.
    std::string id;
};

/// @brief A job's result; `resultOf` reads it.
struct JobResult {
    /// @brief The result as JSON.
    std::string json;
};

/// @brief Ends an unfinished job, at once or when its running step has ended.
struct CancelJob {
    /// @brief Which.
    std::string id;
};

/// @brief Stops an unfinished job from taking steps. For an operator.
struct PauseJob {
    /// @brief Which.
    std::string id;
};

/// @brief Lets a paused job go on. For an operator.
struct ResumeJob {
    /// @brief Which.
    std::string id;
};

/// @brief Queues a failed job again. Asks `morph.jobs.mayRepeat` first when its last step may have taken effect.
struct RetryJob {
    /// @brief Which.
    std::string id;
};

/// @brief Removes a job that has ended.
struct DismissJob {
    /// @brief Which.
    std::string id;
};

/// @brief The schedules whose action the caller operates.
struct ListSchedules {};

/// @brief Some schedules.
struct ScheduleList {
    /// @brief The schedules, in the order of the configuration.
    std::vector<ScheduleView> schedules;
};

/// @brief Queues a job of a schedule now. For an operator.
struct RunScheduleNow {
    /// @brief Which schedule.
    std::string id;
};

/// @brief Stops a schedule from occurring. For an operator.
struct PauseSchedule {
    /// @brief Which schedule.
    std::string id;
};

/// @brief Lets a paused schedule occur again, from now on. For an operator.
struct ResumeSchedule {
    /// @brief Which schedule.
    std::string id;
};

/// @brief Starts a job of an action that is registered as `startable`: `Start{ExportSamples{.site = site}}`.
///
/// Its id is `Start.` and the action's; its JSON, schema, computed fields and validator are the action's own.
/// @tparam Action The action the job runs.
template <typename Action>
struct Start {
    /// @brief The action, without a cursor.
    Action action;
};

/// @cond detail
namespace detail {
/// Stores the job of a start, for the caller of the running action.
[[nodiscard]] MORPH_API ::core::async::Task<JobView> startJob(PreparedAction action);
}  // namespace detail
/// @endcond

/// @brief The model clients reach a server's jobs through, `morph.Jobs`. It holds nothing.
///
/// Each action answers for the caller: a job that is neither the caller's own nor one the caller operates
/// (`IAuthorizer::operatesJobs`) is refused as one that does not exist, `morph.jobs.notFound`.
struct Jobs {
    /// @brief Starts a job of `Action`.
    /// @param start The action.
    /// @return The job, stored.
    /// @throws morph::model::ActionRefusal what the action's payload guard throws, `morph.jobs.resumeGiven` or
    ///         `morph.jobs.tooMany`.
    template <typename Action>
    [[nodiscard]] static ::core::async::Task<JobView> execute(Start<Action> const& start) {
        Action const& action = start.action;
        if constexpr (::morph::model::DeclaresGuard<Action>) {
            if constexpr (::morph::model::detail::GuardChecksAction<typename Action::guard, Action>) {
                Action::guard::check(action);
            }
        }
        using Traits = ::morph::model::ActionTraits<Action>;
        if constexpr (detail::hasOptionalResume<Action>()) {
            if (action.resume) {
                throw ::morph::model::ActionRefusal{"morph.jobs.resumeGiven", {}, "a job is started without a cursor"};
            }
        }
        auto const ids = detail::judgedAs(detail::kJobsTypeId, ::morph::model::ActionTraits<Start<Action>>::typeId());
        return detail::startJob({.modelType = ids.modelType,
                                 .actionType = ids.actionType,
                                 .payload = Traits::toJson(action),
                                 .schema = Traits::payloadSchema()});
    }

    /// @brief Lists jobs.
    /// @param query Which.
    /// @return One page.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobList> execute(ListJobs query);
    /// @brief Reads one job.
    /// @param query Which.
    /// @return The job.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobView> execute(GetJob query);
    /// @brief Reads a job's result.
    /// @param query Which.
    /// @return The result; refused with `morph.jobs.unfinished` or `morph.jobs.noResult` when there is none.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobResult> execute(GetJobResult query);
    /// @brief Cancels a job.
    /// @param action Which.
    /// @return The job after it.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobView> execute(CancelJob action);
    /// @brief Pauses a job.
    /// @param action Which.
    /// @return The job after it.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobView> execute(PauseJob action);
    /// @brief Resumes a job.
    /// @param action Which.
    /// @return The job after it.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobView> execute(ResumeJob action);
    /// @brief Queues a failed job again.
    /// @param action Which.
    /// @return The job after it; unchanged when the answer to the question was `cancel`.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobView> execute(RetryJob action);
    /// @brief Removes an ended job.
    /// @param action Which.
    /// @return The job as it was.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobView> execute(DismissJob action);
    /// @brief Lists the schedules the caller operates.
    /// @param query Nothing.
    /// @return The schedules.
    [[nodiscard]] MORPH_API static ::core::async::Task<ScheduleList> execute(ListSchedules query);
    /// @brief Queues a job of a schedule now.
    /// @param action Which.
    /// @return The job.
    [[nodiscard]] MORPH_API static ::core::async::Task<JobView> execute(RunScheduleNow action);
    /// @brief Pauses a schedule.
    /// @param action Which.
    /// @return The schedule after it.
    [[nodiscard]] MORPH_API static ::core::async::Task<ScheduleView> execute(PauseSchedule action);
    /// @brief Resumes a schedule.
    /// @param action Which.
    /// @return The schedule after it.
    [[nodiscard]] MORPH_API static ::core::async::Task<ScheduleView> execute(ResumeSchedule action);
};

/// @cond detail
namespace detail {
template <typename Result>
struct ResultOf {
    using type = Result;
};
template <typename R, typename C>
struct ResultOf<Step<R, C>> {
    using type = R;
};
}  // namespace detail
/// @endcond

/// @brief Reads the result of a job of `Action`.
/// @tparam Action The job's action.
/// @param reply What `GetJobResult` answered.
/// @return The action's result, or `R` of an action that returns `Step<R, C>`.
/// @throws morph::model::detail::ParseError when the JSON is no such result.
template <typename Action>
[[nodiscard]] auto resultOf(JobResult const& reply) {
    typename detail::ResultOf<typename ::morph::model::ActionTraits<Action>::Result>::type result{};
    static constexpr glz::opts kLenientRead{.null_terminated = false, .error_on_unknown_keys = false};
    if (auto const error = glz::read<kLenientRead>(result, reply.json)) {
        throw ::morph::model::detail::ParseError{glz::format_error(error, reply.json)};
    }
    return result;
}

}  // namespace morph::jobs

/// @brief `Jobs` holds nothing, so one instance serves every caller.
template <>
struct morph::model::ModelFacts<morph::jobs::Jobs> {
    /// @brief It is.
    static constexpr bool stateless = true;
};

BRIDGE_REGISTER_MODEL(morph::jobs::Jobs, "morph.Jobs")
// Doxygen reads a macro call without a semicolon as part of the declaration after it.
/// @cond registrations
BRIDGE_REGISTER_RECORD(morph::jobs::JobView, "Morph_Job")
BRIDGE_REGISTER_RECORD(morph::jobs::ScheduleView, "Morph_Schedule")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::ListJobs, "Morph_ListJobs", morph::model::Loggable::No)
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::GetJob, "Morph_GetJob", morph::model::Loggable::No)
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::GetJobResult, "Morph_GetJobResult", morph::model::Loggable::No)
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::CancelJob, "Morph_CancelJob")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::PauseJob, "Morph_PauseJob")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::ResumeJob, "Morph_ResumeJob")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::RetryJob, "Morph_RetryJob")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::DismissJob, "Morph_DismissJob")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::ListSchedules, "Morph_ListSchedules",
                       morph::model::Loggable::No)
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::RunScheduleNow, "Morph_RunScheduleNow")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::PauseSchedule, "Morph_PauseSchedule")
BRIDGE_REGISTER_ACTION(morph::jobs::Jobs, morph::jobs::ResumeSchedule, "Morph_ResumeSchedule")
// The runner tells of each change itself, and only those who may see the job; a declared effect would tell everyone.
BRIDGE_REGISTER_EFFECTS(morph::jobs::CancelJob, morph::effects::none)
BRIDGE_REGISTER_EFFECTS(morph::jobs::PauseJob, morph::effects::none)
BRIDGE_REGISTER_EFFECTS(morph::jobs::ResumeJob, morph::effects::none)
BRIDGE_REGISTER_EFFECTS(morph::jobs::RetryJob, morph::effects::none)
BRIDGE_REGISTER_EFFECTS(morph::jobs::DismissJob, morph::effects::none)
BRIDGE_REGISTER_EFFECTS(morph::jobs::RunScheduleNow, morph::effects::none)
BRIDGE_REGISTER_EFFECTS(morph::jobs::PauseSchedule, morph::effects::none)
BRIDGE_REGISTER_EFFECTS(morph::jobs::ResumeSchedule, morph::effects::none)
/// @endcond

/// @brief The traits of a start: those of the action it starts, with its own id and result.
/// @tparam Action The action the job runs.
template <typename Action>
struct morph::model::ActionTraits<morph::jobs::Start<Action>> {
    /// @brief The stored job.
    using Result = ::morph::jobs::JobView;
    /// @brief The id.
    /// @return `Start.` and the action's id.
    static std::string_view typeId() {
        static std::string const text =
            std::string{::morph::jobs::detail::kStartPrefix} + std::string{ActionTraits<Action>::typeId()};
        return text;
    }
    /// @brief A start is journaled.
    static constexpr Loggable loggable = Loggable::Yes;
    /// @brief The fingerprint of the action's payload.
    /// @return It.
    static std::string const& payloadSchema() { return ActionTraits<Action>::payloadSchema(); }
    /// @brief The action's JSON.
    /// @param start The start.
    /// @return It.
    static std::string toJson(::morph::jobs::Start<Action> const& start) {
        return ActionTraits<Action>::toJson(start.action);
    }
    /// @brief Reads the action's JSON.
    /// @param json The JSON.
    /// @return The start.
    static ::morph::jobs::Start<Action> fromJson(std::string_view json) {
        return {.action = ActionTraits<Action>::fromJson(json)};
    }
    /// @brief The job as JSON.
    /// @param job The job.
    /// @return It.
    static std::string resultToJson(Result const& job) {
        return ActionTraits<::morph::jobs::GetJob>::resultToJson(job);
    }
    /// @brief Reads a job.
    /// @param json The JSON.
    /// @return The job.
    static Result resultFromJson(std::string_view json) {
        return ActionTraits<::morph::jobs::GetJob>::resultFromJson(json);
    }
};

/// @brief A start may run when its action may.
/// @tparam Action The action the job runs.
template <typename Action>
struct morph::model::ActionValidator<morph::jobs::Start<Action>> {
    /// @brief The action's own validator.
    /// @param start The start.
    /// @return Its answer.
    static bool ready(::morph::jobs::Start<Action> const& start) {
        return ActionValidator<Action>::ready(start.action);
    }
};

/// @brief A start's fields are its action's.
/// @tparam Action The action the job runs.
template <typename Action>
struct morph::model::detail::ActionFields<morph::jobs::Start<Action>> {
    /// @brief The action.
    using type = Action;
    /// @brief The action within the start.
    /// @param start The start.
    /// @return It.
    [[nodiscard]] static constexpr Action& of(::morph::jobs::Start<Action>& start MORPH_LIFETIMEBOUND) noexcept {
        return start.action;
    }
};

/// @cond detail
namespace morph::jobs::detail {
template <typename Action>
bool registerStartOnce() {
    using StartAction = Start<Action>;
    using Traits = ::morph::model::ActionTraits<StartAction>;
#ifndef MORPH_CLIENT_ONLY
    ::morph::model::detail::registerActionOnce<Jobs, StartAction>(kJobsTypeId, Traits::typeId());
    ::morph::model::detail::registerActionResultOnce<StartAction>(Traits::typeId());
    ::morph::effects::detail::registerEffectsOnce<StartAction, ::morph::effects::none>();
#endif
    return ::morph::model::detail::registerActionExecutorOnce<Jobs, StartAction>(kJobsTypeId, Traits::typeId());
}
}  // namespace morph::jobs::detail
/// @endcond
