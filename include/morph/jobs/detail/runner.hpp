// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <atomic>
#include <chrono>
#include <core/async/StopToken.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../../core/changes.hpp"
#include "../../core/confirmation.hpp"
#include "../../core/detail/procedure_host.hpp"
#include "../../core/owner_strand.hpp"
#include "../../core/registry.hpp"
#include "../../session/session.hpp"
#include "../../table/runtime.hpp"
#include "../jobs_config.hpp"
#include "../jobs_control.hpp"
#include "../schedule.hpp"
#include "desk.hpp"

/// @file
/// @brief The runner of a backend's jobs, and what it needs of that backend. Specified in `docs/spec/core/jobs.md`.

namespace morph::jobs::detail {

/// @brief One step, as its backend is asked to run it.
struct StepCall {
    /// @brief The registration of its action.
    Registration const* action = nullptr;
    /// @brief The job.
    std::string jobId;
    /// @brief The action's JSON, the cursor in it.
    std::string payload;
    /// @brief Whom it runs as, with the step's key as `requestId`.
    ::morph::session::Context session;
    /// @brief `job`, and the step's key.
    ::morph::session::RunOrigin origin;
    /// @brief Asks a Task handler to stop.
    std::shared_ptr<::core::async::StopSource> stop;
};

/// @brief The instance a step runs on, or why there is none.
struct OpenedStep {
    /// @brief The instance; a null `holder` when the step was refused.
    ::morph::procedure::detail::SharedRef ref;
    /// @brief Whether `ref` counts in the backend's directory and must be given back.
    bool shared = false;
    /// @brief Whether an authorizer refused the job's principal.
    bool unauthorized = false;
    /// @brief Any other reason there is no instance; the action was not reached.
    std::exception_ptr error;
};

/// @brief How a step ended.
struct StepOutcome {
    /// @brief Whether an authorizer refused it.
    bool unauthorized = false;
    /// @brief Whether the action was called, or may have been.
    bool reached = false;
    /// @brief The action's result as JSON, when `error` is null.
    std::string result;
    /// @brief The bytes of the file it returned; null when it returned none.
    std::shared_ptr<std::string> file;
    /// @brief What the action threw, or why it was not reached.
    std::exception_ptr error;
};

/// @brief A backend, as its runner sees it. Every member may be called from any thread.
// NOLINTBEGIN(cppcoreguidelines-special-member-functions)
class IJobHost {
public:
    virtual ~IJobHost() = default;

    /// @brief Holds the backend for one step, from before its claim until its outcome is saved.
    /// @return What keeps it; null when the backend shuts down or is gone, and no step may start.
    [[nodiscard]] virtual std::shared_ptr<void> hold() = 0;

    /// @brief The backend's clock.
    /// @return Now.
    [[nodiscard]] virtual ::morph::time::DateTime now() const = 0;

    /// @brief The longest the runner sleeps while it waits for an instant, so that a clock that was set is noticed.
    /// @return A positive time.
    [[nodiscard]] virtual std::chrono::milliseconds clockRecheck() const = 0;

    /// @brief Authorizes a step and finds or makes its instance. Only while the backend is held.
    /// @param call The step; borrowed until @p done is called.
    /// @param done Called once, on any thread.
    virtual void open(StepCall const& call, std::function<void(OpenedStep)> done) = 0;

    /// @brief Tells whoever watches what a step changed.
    /// @param changes   The changes.
    /// @param principal The job's principal.
    virtual void announce(::morph::effects::Changes changes, std::string const& principal) = 0;

    /// @brief Tells those who may see a job or a schedule that it changed; nothing once the backend is gone.
    /// @param notice What changed.
    virtual void tell(Notice notice) = 0;

    /// @brief The text a client may see of an error the framework did not raise itself. Logs the error in full.
    /// @param error The error.
    /// @param call  The step it ended.
    /// @return The text.
    [[nodiscard]] virtual std::string errorText(std::exception const& error, StepCall const& call) = 0;

    /// @brief The actions the backend runs.
    /// @return The dispatcher.
    [[nodiscard]] virtual ::morph::model::detail::ActionDispatcher& dispatcher() = 0;

    /// @brief The directory, strands and timers of the backend. Only while the backend is held.
    /// @return The host its procedures use.
    [[nodiscard]] virtual std::shared_ptr<::morph::procedure::detail::IProcedureHost> procedures() = 0;

    /// @brief What a table's action reads. Only while the backend is held.
    /// @return The runtime, or null for a backend without one.
    [[nodiscard]] virtual ::morph::table::TableRuntime const* tables() = 0;
};
// NOLINTEND(cppcoreguidelines-special-member-functions)

/// @brief What a notice changes: the row of its record, or the whole record when the row appeared, and whole the
///        records derived from it.
/// @param notice The notice.
/// @return The changes; none when this process has no such record.
[[nodiscard]] MORPH_API ::morph::effects::Changes changesOf(Notice const& notice);

/// @brief What a person is asked before a job goes on whose last step may have run: `repeat` or `cancel`.
/// @param job The job.
/// @return The question, which is another one for another job.
[[nodiscard]] MORPH_API ::morph::model::Question repeatQuestion(JobRecord const& job);

/// @brief Runs one step on its instance's strand, behind the actions queued there.
/// @param host The backend, which the caller holds until @p done was called.
/// @param call The step.
/// @param done Called once, on any thread.
void runStep(std::shared_ptr<IJobHost> const& host, std::shared_ptr<StepCall const> call,
             std::function<void(StepOutcome)> done);

/// @brief Runs a backend's jobs: reads the due ones, claims each before its step, and saves how the step ended.
///
/// All its state, and every call of the store, belongs to one strand over `JobsConfig::storeWork`. It is shared: each
/// task on that strand holds it.
class Runner final : public std::enable_shared_from_this<Runner> {
public:
    /// @param config   Validated.
    /// @param host     The backend.
    /// @param fallback Where the store's calls run when the configuration names no executor. Borrowed.
    MORPH_API Runner(JobsConfig config, std::shared_ptr<IJobHost> host, ::morph::exec::IExecutor& fallback);
    Runner(Runner const&) = delete;
    Runner& operator=(Runner const&) = delete;
    Runner(Runner&&) = delete;
    Runner& operator=(Runner&&) = delete;
    /// @brief Waits for a timer's callback still running: it uses the runner without holding it.
    MORPH_API ~Runner();

    /// @brief Looks for work now. Also what starts the runner.
    MORPH_API void wake();
    /// @brief Starts no further step, and asks the repeatable steps to stop once the grace has passed.
    MORPH_API void beginShutdown();
    /// @brief Ends the timers and waits for a callback still running. An outcome the store refuses is lost from then
    ///        on, and its step is interrupted.
    MORPH_API void stopTimers();
    /// @brief Asks every running step to stop, as `beginShutdown` does after the grace; for a backend that goes.
    /// @param unrepeatableToo Also the steps whose action is not repeatable.
    MORPH_API void stopSteps(bool unrepeatableToo);

    /// @brief The verbs of `JobsControl`.
    enum class Verb : std::uint8_t { Cancel, Pause, Resume, Retry, Dismiss, Find };
    /// @brief Runs @p verb on a job.
    /// @param verb   Which.
    /// @param jobId  The job.
    /// @param answer Called once, on the runner's strand.
    MORPH_API void act(Verb verb, std::string jobId, JobsControl::Answer answer);
    /// @brief Queues a failed job again, unless its last step may have run and nobody confirmed that it be repeated.
    /// @param jobId     The job.
    /// @param confirmed Whether somebody did.
    /// @param answer    Called once, on the runner's strand; with a `ConfirmationRequired` when somebody must be
    /// asked.
    MORPH_API void retry(std::string jobId, bool confirmed, JobsControl::Answer answer);
    /// @brief Stores a job a client starts, created now, unless its principal has too many unfinished ones.
    /// @param job    Its row.
    /// @param answer Called once, on the runner's strand.
    MORPH_API void start(JobRecord job, JobsControl::Answer answer);
    /// @brief The jobs a query finds.
    using Rows = std::function<void(std::expected<std::vector<JobRecord>, std::exception_ptr>)>;
    /// @brief Reads jobs from the store.
    /// @param query  Which.
    /// @param answer Called once, on the runner's strand.
    MORPH_API void list(JobQuery query, Rows answer);

    /// @brief `JobsControl::schedules`.
    /// @param answer Called once, on the runner's strand.
    MORPH_API void schedules(JobsControl::ScheduleAnswer answer);
    /// @brief `JobsControl::pauseSchedule` and `resumeSchedule`.
    /// @param scheduleId The schedule.
    /// @param paused     Whether it is to be paused.
    /// @param answer     Called once, on the runner's strand.
    MORPH_API void setSchedulePaused(std::string scheduleId, bool paused, JobsControl::ScheduleAnswer answer);
    /// @brief `JobsControl::runSchedule`.
    /// @param scheduleId The schedule.
    /// @param startedBy  Who asked.
    /// @param answer     Called once, on the runner's strand.
    MORPH_API void runSchedule(std::string scheduleId, std::string startedBy, JobsControl::Answer answer);

private:
    /// A job whose step runs, or whose outcome is not saved yet.
    struct Active {
        JobRecord row;
        Registration const* action = nullptr;
        std::shared_ptr<void> held;
        std::shared_ptr<StepCall const> call;
        ::morph::async::detail::TimeoutScheduler::Handle timer{0};
        /// The step has ended; only the save is missing.
        bool ended = false;
        /// Why its stop was requested, beside a cancel.
        bool timedOut = false;
        bool interrupted = false;
    };
    using ActiveMap = std::map<std::string, Active, std::less<>>;

    void postFromTimer(std::function<void(Runner&)> work);
    void stepOverdue(std::shared_ptr<StepCall const> const& call);
    void tick();
    bool takeDue();
    bool take(JobRecord row);
    bool settleBeforeStep(JobRecord& row, Registration const* action);
    void claim(JobRecord row, Registration const& action, std::shared_ptr<void> held);
    void stepEnded(std::string const& jobId, StepOutcome const& outcome);
    void applyOutcome(Active& active, StepOutcome const& outcome);
    void applyResult(Active& active, StepOutcome const& outcome);
    bool keepFile(Active& active, std::string const& result, std::shared_ptr<std::string> const& bytes);
    void applyFailure(Active& active, std::exception_ptr const& error);
    void fail(JobRecord& row, JobError error);
    void end(JobRecord& row, JobState state);
    void saveEnded(std::string const& jobId);
    ScheduleState& stateOf(Schedule const& schedule);
    void saveState(ScheduleState state);
    void queueOccurrences();
    void queueOccurrencesOf(Schedule const& schedule, ::morph::time::DateTime now);
    void queueOccurrence(Schedule const& schedule, ::morph::time::DateTime occurrence);
    std::vector<JobRecord> unfinishedOf(Schedule const& schedule);
    std::optional<::morph::time::DateTime> nextOf(Schedule const& schedule);
    Schedule const& declared(std::string const& scheduleId) const;
    ScheduleStatus statusOf(Schedule const& schedule);
    void saveAndTell(JobRecord const& row, bool atOnce);
    void insertAndTell(JobRecord const& row);
    void tellOf(JobRecord const& row, bool atOnce, bool appeared = false);
    void tellOf(Schedule const& schedule);
    void quietOver(std::string const& jobId);
    void discardFile(JobRecord const& row);
    void sweep(JobRecord const& row);
    void removeRow(JobRecord const& row);
    void removeExpired();
    void removeSurplus(std::string const& principal);
    void sleep();
    void storeFailed(std::string_view what);
    JobRecord change(Verb verb, std::string const& jobId);
    bool changeRow(Verb verb, JobRecord& row, bool inFlight);
    void retryRow(JobRecord& row, bool inFlight);
    void requestStops(bool unrepeatableToo);

    JobsConfig const _config;
    std::shared_ptr<IZoneRules const> const _zones;
    std::shared_ptr<IJobHost> const _host;
    ::morph::procedure::detail::LazyTimeouts _timeouts;
    std::atomic<bool> _timersStopped{false};
    std::atomic<bool> _tickPosted{false};

    // Strand state.
    ActiveMap _active;
    // What the store holds of the schedules, read once; empty until then.
    std::optional<std::map<std::string, ScheduleState, std::less<>>> _scheduleStates;
    // The jobs told of less than `kTellEvery` ago, and what is still to be told of them.
    std::map<std::string, std::optional<Notice>, std::less<>> _quiet;
    bool _closing = false;
    ::morph::async::detail::TimeoutScheduler::Handle _wakeTimer{0};
    // How long to leave the store alone after it threw; 0 when it did not.
    std::chrono::milliseconds _storeWait{0};

    ::morph::exec::OwnerStrand _strand;
};

}  // namespace morph::jobs::detail
