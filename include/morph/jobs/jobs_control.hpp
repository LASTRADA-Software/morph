// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "job.hpp"
#include "morph/export.hpp"
#include "schedule.hpp"

/// @file
/// @brief `morph::jobs::JobsControl`: a backend's jobs, for the application's own server code.
///
/// Specified in `docs/spec/core/jobs.md`, "Cancel and pause" and "Failure and retry".

namespace morph::jobs {

/// @cond detail
namespace detail {
class Runner;
}  // namespace detail
/// @endcond

/// @brief Acts on the jobs of one backend: `RemoteServer::jobs()` or `LocalBackend::jobs()`.
///
/// It checks no rights: it is for code of the server, not for a client. Callable from any thread. Each verb is handed
/// to the runner, which alone writes rows, and answers through a callback on the runner's strand. The callback gets
/// the job as it then is, or what refused it: an `ActionRefusal` with a code of `docs/spec/core/jobs.md`, or what the
/// store threw. The callback must not throw or block. A backend that is gone, or that runs no jobs, answers with
/// `std::runtime_error`.
class JobsControl {
public:
    /// @brief The job after the verb, or why it was refused.
    using Answer = std::function<void(std::expected<JobRecord, std::exception_ptr>)>;
    /// @brief The schedules asked for as they stand, or why there are none.
    using ScheduleAnswer = std::function<void(std::expected<std::vector<ScheduleStatus>, std::exception_ptr>)>;

    /// @brief Made by a backend.
    /// @param runner The backend's runner; null when it runs no jobs.
    explicit JobsControl(std::weak_ptr<detail::Runner> runner) : _runner{std::move(runner)} {}

    /// @brief Ends the job: at once when no step of it runs, else once that step has ended. An unfinished job only.
    /// @param jobId The job.
    /// @param answer Called once.
    MORPH_API void cancel(std::string jobId, Answer answer) const;
    /// @brief Stops the job from taking steps until it is resumed. A step that runs is not stopped.
    /// @param jobId The job.
    /// @param answer Called once.
    MORPH_API void pause(std::string jobId, Answer answer) const;
    /// @brief Lets a paused job go on, or withdraws a pause that waits for a step to end.
    /// @param jobId The job.
    /// @param answer Called once.
    MORPH_API void resume(std::string jobId, Answer answer) const;
    /// @brief Queues a failed job again, from the step that failed. It does not ask whether that step may be repeated.
    /// @param jobId The job.
    /// @param answer Called once.
    MORPH_API void retry(std::string jobId, Answer answer) const;
    /// @brief Removes a job that has ended.
    /// @param jobId The job.
    /// @param answer Called once, with the job as it was.
    MORPH_API void dismiss(std::string jobId, Answer answer) const;
    /// @brief The job as it is.
    /// @param jobId The job.
    /// @param answer Called once.
    MORPH_API void find(std::string jobId, Answer answer) const;

    /// @brief Every declared schedule, in the order of the configuration.
    /// @param answer Called once.
    MORPH_API void schedules(ScheduleAnswer answer) const;
    /// @brief Stops a schedule from occurring. A job it has queued goes on.
    /// @param scheduleId The schedule.
    /// @param answer     Called once, with this one.
    MORPH_API void pauseSchedule(std::string scheduleId, ScheduleAnswer answer) const;
    /// @brief Lets a paused schedule occur again, from now on: what fell in the pause is not missed.
    /// @param scheduleId The schedule.
    /// @param answer     Called once, with this one.
    MORPH_API void resumeSchedule(std::string scheduleId, ScheduleAnswer answer) const;
    /// @brief Queues a job of a schedule now, paused or not, as the schedule's principal. Refused while a job of it is
    ///        unfinished.
    /// @param scheduleId The schedule.
    /// @param startedBy  Who asked, for the job's row.
    /// @param answer     Called once, with the job.
    MORPH_API void runSchedule(std::string scheduleId, std::string startedBy, Answer answer) const;

private:
    std::weak_ptr<detail::Runner> _runner;
};

/// @brief The id of the step the calling action runs as: `<job id>#<number>`, the same each time the step is run.
/// @return The id, or empty text outside a job's step. It points into the run's origin, so copy it to keep it.
[[nodiscard]] MORPH_API std::string_view stepKey() noexcept;

}  // namespace morph::jobs
