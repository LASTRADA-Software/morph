// SPDX-License-Identifier: Apache-2.0

#include "morph/jobs/detail/runner.hpp"

#include <algorithm>
#include <chrono>
#include <core/async/Cancellation.hpp>
#include <cstddef>
#include <exception>
#include <expected>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "morph/core/action_refusal.hpp"
#include "morph/core/changes.hpp"
#include "morph/core/confirmation.hpp"
#include "morph/core/effects.hpp"
#include "morph/core/logger.hpp"
#include "morph/forms/forms.hpp"
#include "morph/journal/journal.hpp"
#include "morph/util/json_write.hpp"

namespace morph::jobs {

using namespace std::chrono_literals;
using ::morph::model::ActionRefusal;
using ::morph::time::DateTime;

void JobsConfig::validate() const {
    auto const require = [](bool holds, char const* what) {
        if (!holds) {
            throw std::invalid_argument{std::string{"JobsConfig: "} + what};
        }
    };
    require(store != nullptr, "store must not be null");
    require(maxRunning >= 1 && maxRunning <= 64, "maxRunning must be 1 to 64");
    require(maxUnfinishedPerPrincipal >= 1, "maxUnfinishedPerPrincipal must be at least 1");
    require(maxKeptPerPrincipal >= 1, "maxKeptPerPrincipal must be at least 1");
    require(pollInterval >= 10ms && pollInterval <= 60s, "pollInterval must be 10 ms to 60 s");
    require(shutdownGrace >= 0ms && shutdownGrace <= 60s, "shutdownGrace must be 0 to 60 s");
    if (std::ranges::any_of(detail::registry().all(), &detail::Registration::file)) {
        require(files != nullptr && files->keepsFiles(), "files must be a store that keeps files: a job returns one");
    }
    auto const rules = zones ? zones : systemZones();
    std::set<std::string_view> seen;
    for (auto const& schedule : schedules) {
        detail::validateSchedule(schedule, *rules);
        if (!seen.insert(schedule.id).second) {
            throw std::invalid_argument{"JobsConfig: the schedule `" + schedule.id + "` is declared twice"};
        }
    }
}

std::string_view stepKey() noexcept {
    auto const* const origin = ::morph::session::currentOrigin();
    return origin != nullptr && origin->kind == "job" ? std::string_view{origin->text} : std::string_view{};
}

namespace {

/// @brief Calls @p ask with the runner, or answers that there is none.
template <typename Answer, typename Ask>
void withRunner(std::weak_ptr<detail::Runner> const& runner, Answer const& answer, Ask const& ask) {
    if (auto const held = runner.lock()) {
        ask(*held);
    } else {
        answer(std::unexpected(
            std::make_exception_ptr(std::runtime_error{"morph::jobs: this backend runs no jobs, or is gone"})));
    }
}

void hand(std::weak_ptr<detail::Runner> const& runner, detail::Runner::Verb verb, std::string jobId,
          JobsControl::Answer answer) {
    withRunner(runner, answer, [&](detail::Runner& held) { held.act(verb, std::move(jobId), std::move(answer)); });
}

}  // namespace

void JobsControl::cancel(std::string jobId, Answer answer) const {
    hand(_runner, detail::Runner::Verb::Cancel, std::move(jobId), std::move(answer));
}
void JobsControl::pause(std::string jobId, Answer answer) const {
    hand(_runner, detail::Runner::Verb::Pause, std::move(jobId), std::move(answer));
}
void JobsControl::resume(std::string jobId, Answer answer) const {
    hand(_runner, detail::Runner::Verb::Resume, std::move(jobId), std::move(answer));
}
void JobsControl::retry(std::string jobId, Answer answer) const {
    hand(_runner, detail::Runner::Verb::Retry, std::move(jobId), std::move(answer));
}
void JobsControl::dismiss(std::string jobId, Answer answer) const {
    hand(_runner, detail::Runner::Verb::Dismiss, std::move(jobId), std::move(answer));
}
void JobsControl::find(std::string jobId, Answer answer) const {
    hand(_runner, detail::Runner::Verb::Find, std::move(jobId), std::move(answer));
}
void JobsControl::schedules(ScheduleAnswer answer) const {
    withRunner(_runner, answer, [&](detail::Runner& held) { held.schedules(std::move(answer)); });
}
void JobsControl::pauseSchedule(std::string scheduleId, ScheduleAnswer answer) const {
    withRunner(_runner, answer,
               [&](detail::Runner& held) { held.setSchedulePaused(std::move(scheduleId), true, std::move(answer)); });
}
void JobsControl::resumeSchedule(std::string scheduleId, ScheduleAnswer answer) const {
    withRunner(_runner, answer,
               [&](detail::Runner& held) { held.setSchedulePaused(std::move(scheduleId), false, std::move(answer)); });
}
void JobsControl::runSchedule(std::string scheduleId, std::string startedBy, Answer answer) const {
    withRunner(_runner, answer, [&](detail::Runner& held) {
        held.runSchedule(std::move(scheduleId), std::move(startedBy), std::move(answer));
    });
}

namespace detail {

namespace {

/// @brief What @p make returns, or what it threw.
template <typename Make>
auto attempt(Make const& make) -> std::expected<decltype(make()), std::exception_ptr> {
    try {
        return make();
    } catch (...) {
        return std::unexpected(std::current_exception());
    }
}

/// @brief How long a step waits after its action could not be reached.
constexpr std::chrono::milliseconds kUnreachedWait{10'000};
/// @brief The first and the longest wait after the store threw.
constexpr std::chrono::milliseconds kStoreWaitFirst{1'000};
constexpr std::chrono::milliseconds kStoreWaitMost{60'000};
/// @brief The shortest time between two tellings of a job that did not change its state.
constexpr std::chrono::milliseconds kTellEvery{500};
/// @brief The most expired rows removed at a time.
constexpr std::size_t kSweep = 100;

DateTime later(DateTime now, std::chrono::milliseconds wait) { return DateTime{now.value + wait}; }

/// @brief The wait before attempt `attempt + 1`.
std::chrono::milliseconds repeatWait(Repeat const& repeat, int attempt) {
    auto wait = repeat.first;
    for (int done = 1; done < attempt && wait < repeat.most; ++done) {
        wait *= 2;
    }
    return std::min(wait, repeat.most);
}

std::string keyOf(JobRecord const& row) { return row.id + "#" + std::to_string(row.step); }

/// @brief Whether the framework raised @p error about the payload, so that a repeat would raise it again.
bool aboutPayload(std::exception_ptr const& error) {
    try {
        std::rethrow_exception(error);
    } catch (::morph::model::detail::RequestError const&) {
        return true;
    } catch (::morph::model::detail::ParseError const&) {
        return true;
    } catch (::morph::model::ValidationError const&) {
        return true;
    } catch (::morph::forms::QuantityDecodeError const&) {
        return true;
    } catch (...) {
        return false;
    }
}

std::string textOf(std::exception_ptr const& error) {
    try {
        std::rethrow_exception(error);
    } catch (std::exception const& exc) {
        return exc.what();
    } catch (...) {
        return "unknown exception";
    }
}

[[noreturn]] void refuse(std::string code, std::string const& message) {
    throw ActionRefusal{std::move(code), {}, message};
}

std::vector<JobState> unfinishedStates() { return {JobState::Queued, JobState::Running, JobState::Paused}; }

}  // namespace

::morph::effects::Changes changesOf(Notice const& notice) {
    ::morph::effects::Changes changes;
    auto const& resolved = ::morph::effects::detail::resolved();
    if (resolved.recordNamed(notice.record) == nullptr) {
        return changes;
    }
    std::string const record{notice.record};
    std::optional<std::vector<glz::raw_json>> keys;
    // A list that does not hold the row has nothing a key could name, so a new row changes every list.
    if (!notice.appeared) {
        keys.emplace().emplace_back(::morph::json::write(notice.id).value());
    }
    ::morph::effects::detail::addRecordChange(changes, record, std::move(keys));
    ::morph::effects::detail::addDerivedChanges(resolved, record, changes);
    return changes;
}

::morph::model::Question repeatQuestion(JobRecord const& job) {
    return {.id = "repeat." + job.id,
            .code = "morph.jobs.mayRepeat",
            .args = {{.name = "action", .value = job.actionType}},
            .answers = {"repeat", "cancel"},
            .suggested = "cancel",
            .message = "the last step of the job may have taken effect; run it again?"};
}

Runner::Runner(JobsConfig config, std::shared_ptr<IJobHost> host, ::morph::exec::IExecutor& fallback)
    : _config{std::move(config)},
      _zones{_config.zones ? _config.zones : systemZones()},
      _host{std::move(host)},
      _strand{_config.storeWork ? *_config.storeWork : fallback} {}

Runner::~Runner() { _timeouts.stop(); }

/// Posts @p work from a timer's callback without holding the runner there: the last reference must not go on the
/// timers' own thread. `this` is valid, because `~Runner` waits for the callback.
void Runner::postFromTimer(std::function<void(Runner&)> work) {
    _strand.postTask([weak = weak_from_this(), work = std::move(work)] {
        if (auto const self = weak.lock()) {
            work(*self);
        }
    });
}

void Runner::wake() {
    if (!_tickPosted.exchange(true)) {
        _strand.postTask([self = shared_from_this()] { self->tick(); });
    }
}

void Runner::beginShutdown() {
    _strand.postTask([self = shared_from_this()] {
        if (std::exchange(self->_closing, true)) {
            return;
        }
        if (self->_config.shutdownGrace <= 0ms) {
            self->requestStops(false);
            return;
        }
        self->_timeouts.get()->schedule(self->_config.shutdownGrace, [raw = self.get()] {
            raw->postFromTimer([](Runner& runner) { runner.requestStops(false); });
        });
    });
}

void Runner::stopTimers() {
    _timersStopped = true;
    _timeouts.stop();
    // An outcome that could not be saved is not tried again without a timer, so it must not keep the backend.
    _strand.postTask([self = shared_from_this()] {
        self->_closing = true;
        std::erase_if(self->_active, [](auto const& entry) { return entry.second.ended; });
    });
}

void Runner::stopSteps(bool unrepeatableToo) {
    _strand.postTask([self = shared_from_this(), unrepeatableToo] {
        self->_closing = true;
        self->requestStops(unrepeatableToo);
    });
}

void Runner::stepOverdue(std::shared_ptr<StepCall const> const& call) {
    auto const found = _active.find(call->jobId);
    if (found != _active.end() && !found->second.ended && found->second.call == call) {
        found->second.timedOut = true;
        call->stop->request_stop();
    }
}

void Runner::requestStops(bool unrepeatableToo) {
    for (auto& [jobId, active] : _active) {
        if (!active.ended && (unrepeatableToo || active.action->options.repeat)) {
            active.interrupted = true;
            active.call->stop->request_stop();
        }
    }
}

void Runner::tick() {
    _tickPosted = false;
    try {
        std::vector<std::string> unsaved;
        for (auto const& [jobId, active] : _active) {
            if (active.ended) {
                unsaved.push_back(jobId);
            }
        }
        for (auto const& jobId : unsaved) {
            saveEnded(jobId);
        }
        removeExpired();
        if (!_closing) {
            queueOccurrences();
        }
        while (!_closing && takeDue()) {
        }
        _storeWait = 0ms;
    } catch (std::exception const& error) {
        storeFailed(error.what());
    } catch (...) {
        storeFailed("unknown exception");
    }
    sleep();
}

void Runner::storeFailed(std::string_view what) {
    _storeWait = _storeWait == 0ms ? kStoreWaitFirst : std::min(_storeWait * 2, kStoreWaitMost);
    ::morph::log::logError("[jobs] the job store failed; it is asked again in {} ms: {}", _storeWait.count(), what);
}

void Runner::sleep() {
    if (_timersStopped) {
        return;
    }
    auto wait = _config.pollInterval;
    if (_storeWait > 0ms) {
        wait = _storeWait;
    } else if (!_closing) {
        try {
            auto const now = _host->now();
            auto next = _config.store->nextReady(now);
            for (auto const& schedule : _config.schedules) {
                if (auto const occurs = nextOf(schedule); occurs && (!next || *occurs < *next)) {
                    next = occurs;
                }
            }
            if (next) {
                wait = std::min({wait, _host->clockRecheck(), std::max(next->value - now.value, 1ms)});
            }
        } catch (std::exception const& error) {
            storeFailed(error.what());
            wait = _storeWait;
        }
    }
    auto const timeouts = _timeouts.get();
    timeouts->cancel(_wakeTimer);
    _wakeTimer = timeouts->schedule(wait, [this] { postFromTimer([](Runner& runner) { runner.wake(); }); });
}

bool Runner::takeDue() {
    if (_active.size() >= _config.maxRunning) {
        return false;
    }
    std::vector<std::string> running;
    running.reserve(_active.size());
    for (auto const& [jobId, active] : _active) {
        running.push_back(jobId);
    }
    auto rows = _config.store->due(_host->now(), running, _config.maxRunning - _active.size());
    bool again = false;
    for (auto& row : rows) {
        // A row that was settled without a step took no slot, and may have freed its lane.
        again = take(std::move(row)) || again;
    }
    return again;
}

/// Settles or starts one due row. Returns whether it was settled without a step.
bool Runner::take(JobRecord row) {
    auto const* const action = registry().find(row.modelType, row.actionType);
    // What inserted a job in its own transaction told nobody of it, so the first word of one is that it appeared.
    bool const unheard = !row.startedAt.hasValue();
    if (settleBeforeStep(row, action)) {
        _config.store->save(row);
        tellOf(row, true, unheard);
        if (hasEnded(row.state)) {
            removeSurplus(row.principal);
        }
        return true;
    }
    if (auto held = _host->hold()) {
        claim(std::move(row), *action, std::move(held));
    }
    return false;
}

/// What a due row needs instead of its step: a stored cancel, an interruption that fails the job, a stored pause, or
/// a payload this build cannot run. Returns whether there was one.
bool Runner::settleBeforeStep(JobRecord& row, Registration const* action) {
    if (row.requested == Requested::Cancel) {
        end(row, JobState::Cancelled);
        return true;
    }
    if (action == nullptr) {
        row.mayHaveRun = row.attempt > 0;
        fail(row, {.code = "morph.jobs.unknownAction", .args = {}, .message = "this server does not run the action"});
        return true;
    }
    // No step of it runs here, so a counted attempt was interrupted, or waits to be repeated.
    int const allowed = action->options.repeat ? action->options.repeat->attempts : 1;
    if (row.attempt >= allowed) {
        row.mayHaveRun = !action->options.repeat;
        fail(row, {.code = "morph.jobs.interrupted", .args = {}, .message = "the server ended during a step"});
        return true;
    }
    if (row.requested == Requested::Pause) {
        row.requested = Requested::Nothing;
        row.state = JobState::Paused;
        return true;
    }
    if (row.schema != action->schema) {
        auto const* const migration =
            ::morph::journal::defaultPayloadMigrations().find(row.modelType, row.actionType, row.schema);
        std::string why = "the payload is of another version";
        if (migration != nullptr) {
            try {
                row.payload = (*migration)(row.payload);
                row.schema = action->schema;
                return false;
            } catch (std::exception const& error) {
                ::morph::log::logError("[jobs] the payload of {} was not migrated: {}", row.id, error.what());
                why = "the payload could not be migrated";
            }
        }
        fail(row, {.code = "morph.jobs.payloadChanged", .args = {}, .message = why});
        return true;
    }
    return false;
}

void Runner::claim(JobRecord row, Registration const& action, std::shared_ptr<void> held) {
    bool const begins = row.state != JobState::Running;
    row.state = JobState::Running;
    row.begun = true;
    row.attempt += 1;
    bool const unheard = !row.startedAt.hasValue();
    if (unheard) {
        row.startedAt = _host->now();
    }
    // Before the step: a claim that is not stored leaves no trace of an attempt the action may have made.
    _config.store->save(row);
    tellOf(row, begins, unheard);

    std::string const jobId = row.id;
    std::string const key = keyOf(row);
    auto call = std::make_shared<StepCall>();
    call->action = &action;
    call->jobId = jobId;
    call->payload = row.payload;
    call->session.principal = row.principal;
    call->session.locale = row.locale;
    call->session.metadata = {row.metadata.begin(), row.metadata.end()};
    call->session.requestId = key;
    call->origin = {.kind = "job", .text = key};
    call->stop = std::make_shared<::core::async::StopSource>();

    Active& active = _active[jobId];
    active.row = std::move(row);
    active.action = &action;
    active.held = std::move(held);
    active.call = call;
    active.timer =
        _timeouts.get()->schedule(action.options.stepTimeout, [this, overdue = std::shared_ptr<StepCall const>{call}] {
            postFromTimer([overdue](Runner& runner) { runner.stepOverdue(overdue); });
        });
    auto const report = [self = shared_from_this(), jobId](StepOutcome outcome) {
        self->_strand.postTask([self, jobId, outcome = std::move(outcome)] { self->stepEnded(jobId, outcome); });
    };
    try {
        runStep(_host, std::move(call), report);
    } catch (...) {
        report(StepOutcome{.error = std::current_exception()});
    }
}

void Runner::stepEnded(std::string const& jobId, StepOutcome const& outcome) {
    auto const found = _active.find(jobId);
    if (found == _active.end() || found->second.ended) {
        return;
    }
    Active& active = found->second;
    _timeouts.get()->cancel(active.timer);
    try {
        applyOutcome(active, outcome);
    } catch (...) {
        applyFailure(active, std::current_exception());
    }
    JobRecord& row = active.row;
    // An ended job has its request cleared: finished work wins.
    if (row.requested != Requested::Nothing) {
        if (row.requested == Requested::Cancel) {
            end(row, JobState::Cancelled);
        } else {
            row.state = JobState::Paused;
            row.requested = Requested::Nothing;
        }
    }
    active.ended = true;
    try {
        saveEnded(jobId);
        wake();
    } catch (std::exception const& error) {
        storeFailed(error.what());
        if (_timersStopped) {
            _active.erase(jobId);
        } else {
            sleep();
        }
    }
}

void Runner::saveEnded(std::string const& jobId) {
    auto const found = _active.find(jobId);
    JobRecord const row = found->second.row;
    saveAndTell(row, row.state != JobState::Running);
    _active.erase(found);
    if (hasEnded(row.state)) {
        removeSurplus(row.principal);
    }
}

void Runner::applyOutcome(Active& active, StepOutcome const& outcome) {
    JobRecord& row = active.row;
    if (outcome.unauthorized) {
        fail(row, {.code = "morph.jobs.unauthorized", .args = {}, .message = "the job's principal may not run it"});
        return;
    }
    if (!outcome.reached) {
        if (aboutPayload(outcome.error)) {
            applyFailure(active, outcome.error);
            return;
        }
        ::morph::log::logWarn("[jobs] step {} did not reach its action and waits: {}", keyOf(row),
                              textOf(outcome.error));
        row.attempt -= 1;
        row.readyAt = later(_host->now(), kUnreachedWait);
        return;
    }
    if (outcome.error) {
        applyFailure(active, outcome.error);
    } else {
        applyResult(active, outcome);
    }
}

void Runner::applyResult(Active& active, StepOutcome const& outcome) {
    JobRecord& row = active.row;
    StepEnd ended;
    if (active.action->endStep != nullptr) {
        ended = active.action->endStep(row.payload, outcome.result);
    } else {
        ended.result = outcome.result;
    }
    if (ended.progress) {
        row.progress = std::move(*ended.progress);
    }
    if (ended.result && ended.result->size() > kMaxResultBytes) {
        ended.refusal = "morph.jobs.resultTooLarge";
    }
    if (!ended.refusal.empty()) {
        row.mayHaveRun = !active.action->options.repeat;
        fail(row, {.code = std::string{ended.refusal}, .args = {}, .message = "the step's result cannot be used"});
        return;
    }
    if (ended.result && active.action->file && !keepFile(active, *ended.result, outcome.file)) {
        return;
    }
    row.attempt = 0;
    row.error.reset();
    if (ended.result) {
        row.result = std::move(*ended.result);
        end(row, JobState::Succeeded);
        return;
    }
    if (ended.payload) {
        row.payload = std::move(*ended.payload);
        row.step += 1;
        row.readyAt = _host->now();
    }
}

/// Gives the file of a finished job to the file store. A job whose file is refused fails, and this answers `false`.
bool Runner::keepFile(Active& active, std::string const& result, std::shared_ptr<std::string> const& bytes) {
    JobRecord& row = active.row;
    std::string reason{"unavailable"};
    try {
        File file;
        if (auto const error = glz::read_json(file, result)) {
            throw std::runtime_error{glz::format_error(error, result)};
        }
        auto const size = bytes->size();
        // The job's id is the key, so a step that ran twice leaves one file.
        auto const ref = _config.files->keep(row.principal, row.id,
                                             {.name = file.name, .type = file.type, .size = size}, std::move(*bytes));
        if (ref) {
            row.file = JobFile{.ref = *ref,
                               .name = std::move(file.name),
                               .type = std::move(file.type),
                               .size = static_cast<std::int64_t>(size)};
            return true;
        }
        reason = ::morph::ui::fileErrorText(ref.error());
    } catch (...) {
        ::morph::log::logError("[jobs] the file of {} was not kept: {}", keyOf(row), textOf(std::current_exception()));
    }
    row.mayHaveRun = !active.action->options.repeat;
    fail(row, {.code = "morph.jobs.file",
               .args = {{.name = "reason", .value = std::move(reason)}},
               .message = "the job's file could not be kept"});
    return false;
}

void Runner::applyFailure(Active& active, std::exception_ptr const& error) {
    JobRecord& row = active.row;
    if (aboutPayload(error)) {
        fail(row, {.code = {}, .args = {}, .message = textOf(error)});
        return;
    }
    JobError kept;
    try {
        std::rethrow_exception(error);
    } catch (ActionRefusal const& refusal) {
        fail(row, {.code = refusal.code(), .args = refusal.args(), .message = refusal.what()});
        return;
    } catch (::core::async::OperationCancelled const&) {
        if (row.requested == Requested::Cancel) {
            end(row, JobState::Cancelled);
            return;
        }
        if (active.interrupted && active.action->options.repeat) {
            // The server stopped it, so the attempt does not count.
            row.attempt -= 1;
            row.readyAt = _host->now();
            return;
        }
        if (active.interrupted) {
            kept = {.code = "morph.jobs.interrupted", .args = {}, .message = "the server ended during a step"};
        } else if (active.timedOut) {
            kept = {.code = "morph.jobs.timeout", .args = {}, .message = "the step took too long"};
        } else {
            kept.message = "the step was cancelled";
        }
    } catch (std::exception const& exc) {
        kept.message = _host->errorText(exc, *active.call);
    } catch (...) {
        kept.message = "unknown exception";
    }
    auto const& repeat = active.action->options.repeat;
    if (repeat && row.attempt < repeat->attempts) {
        row.readyAt = later(_host->now(), repeatWait(*repeat, row.attempt));
        row.error = std::move(kept);
        return;
    }
    row.mayHaveRun = !repeat;
    fail(row, std::move(kept));
}

void Runner::fail(JobRecord& row, JobError error) {
    if (row.requested == Requested::Cancel) {
        row.mayHaveRun = false;
        end(row, JobState::Cancelled);
        return;
    }
    end(row, JobState::Failed);
    row.error = std::move(error);
}

void Runner::end(JobRecord& row, JobState state) {
    auto const now = _host->now();
    auto const* const action = registry().find(row.modelType, row.actionType);
    row.state = state;
    row.requested = Requested::Nothing;
    row.error.reset();
    row.finishedAt = now;
    row.expiresAt = later(now, action != nullptr ? action->options.keepFor : JobOptions{}.keepFor);
}

void Runner::saveAndTell(JobRecord const& row, bool atOnce) {
    _config.store->save(row);
    tellOf(row, atOnce);
}

void Runner::insertAndTell(JobRecord const& row) {
    static_cast<void>(_config.store->insert(row));
    tellOf(row, true, true);
}

/// Drops the file of a job that is about to be removed. A step may have left one that the row does not know of.
void Runner::discardFile(JobRecord const& row) {
    auto const* const action = registry().find(row.modelType, row.actionType);
    if (_config.files && (row.file || (action != nullptr && action->file))) {
        _config.files->discardKept(row.principal, row.id);
    }
}

/// Removes a job nobody asked to remove. One whose file cannot be dropped stays until a later sweep.
void Runner::sweep(JobRecord const& row) {
    try {
        discardFile(row);
    } catch (...) {
        ::morph::log::logError("[jobs] the file of {} was not dropped: {}", row.id, textOf(std::current_exception()));
        return;
    }
    removeRow(row);
}

void Runner::removeRow(JobRecord const& row) {
    _config.store->remove(row.id);
    tellOf(row, true);
}

/// Tells of a job, unless it was just told of and may wait: then once more when that is `kTellEvery` ago.
void Runner::tellOf(JobRecord const& row, bool atOnce, bool appeared) {
    Notice notice{.record = kJobRecord,
                  .id = row.id,
                  .principal = row.principal,
                  .kind = {.modelType = row.modelType, .actionType = row.actionType},
                  .appeared = appeared};
    auto const [quiet, fresh] = _quiet.try_emplace(row.id);
    if (!fresh && !atOnce) {
        quiet->second = std::move(notice);
        return;
    }
    quiet->second.reset();
    _host->tell(std::move(notice));
    if (fresh) {
        quietOver(row.id);
    }
}

/// Starts the wait after a job was told of.
void Runner::quietOver(std::string const& jobId) {
    _timeouts.get()->schedule(kTellEvery, [this, jobId] {
        postFromTimer([jobId](Runner& runner) {
            auto const quiet = runner._quiet.find(jobId);
            if (quiet == runner._quiet.end()) {
                return;
            }
            if (!quiet->second) {
                runner._quiet.erase(quiet);
                return;
            }
            runner._host->tell(*std::exchange(quiet->second, std::nullopt));
            runner.quietOver(jobId);
        });
    });
}

void Runner::tellOf(Schedule const& schedule) {
    _host->tell({.record = kScheduleRecord,
                 .id = schedule.id,
                 .principal = std::nullopt,
                 .kind = {.modelType = schedule.modelType, .actionType = schedule.actionType}});
}

void Runner::removeExpired() {
    std::vector const ended{JobState::Succeeded, JobState::Failed, JobState::Cancelled};
    for (auto const& row :
         _config.store->list({.states = ended, .expiredAt = _host->now(), .oldestFirst = true, .limit = kSweep})) {
        sweep(row);
    }
}

void Runner::removeSurplus(std::string const& principal) {
    JobQuery query{.principal = principal,
                   .states = {{JobState::Succeeded, JobState::Failed, JobState::Cancelled}},
                   .oldestFirst = true};
    auto const kept = _config.store->count(query);
    if (kept <= _config.maxKeptPerPrincipal) {
        return;
    }
    query.limit = kept - _config.maxKeptPerPrincipal;
    for (auto const& row : _config.store->list(query)) {
        sweep(row);
    }
}

/// The schedule's state, a new one's from now on.
ScheduleState& Runner::stateOf(Schedule const& schedule) {
    if (!_scheduleStates) {
        std::map<std::string, ScheduleState, std::less<>> states;
        for (auto& state : _config.store->schedules()) {
            auto stateId = state.id;
            states.insert_or_assign(std::move(stateId), std::move(state));
        }
        _scheduleStates = std::move(states);
    }
    if (auto const known = _scheduleStates->find(schedule.id); known != _scheduleStates->end()) {
        return known->second;
    }
    ScheduleState const fresh{.id = schedule.id, .last = _host->now()};
    _config.store->saveSchedule(fresh);
    return _scheduleStates->emplace(schedule.id, fresh).first->second;
}

/// Stores a schedule's state, then takes it over, so that a store that throws changes nothing.
void Runner::saveState(ScheduleState state) {
    _config.store->saveSchedule(state);
    if (_scheduleStates) {
        auto stateId = state.id;
        _scheduleStates->insert_or_assign(std::move(stateId), std::move(state));
    }
}

void Runner::queueOccurrences() {
    auto const now = _host->now();
    for (auto const& schedule : _config.schedules) {
        if (!stateOf(schedule).paused) {
            queueOccurrencesOf(schedule, now);
        }
    }
}

/// Queues what a schedule owes: one job for all its missed occurrences, when it wants one, then one for each that is
/// not late.
void Runner::queueOccurrencesOf(Schedule const& schedule, DateTime now) {
    auto from = stateOf(schedule).last;
    std::vector<DateTime> owed;
    std::optional<DateTime> skipped;
    try {
        // Exactly `kMissedAfter` late is not missed.
        DateTime const missedUntil{now.value - kMissedAfter - 1ms};
        if (auto const missed = lastOccurrence(schedule.trigger, from, missedUntil, *_zones)) {
            if (schedule.missed == Missed::RunOnce) {
                owed.push_back(*missed);
            } else {
                skipped = missed;
            }
            from = *missed;
        }
        for (auto next = nextOccurrence(schedule.trigger, from, *_zones); next <= now;
             next = nextOccurrence(schedule.trigger, next, *_zones)) {
            owed.push_back(next);
        }
    } catch (std::exception const& error) {
        // The zone rules are the application's; a schedule they fail for must not hold the jobs up.
        ::morph::log::logError("[jobs] the occurrences of the schedule {} are not known: {}", schedule.id,
                               error.what());
        return;
    }
    auto const spend = [&](DateTime occurrence) {
        auto state = stateOf(schedule);
        state.last = occurrence;
        saveState(std::move(state));
        tellOf(schedule);
    };
    if (skipped) {
        spend(*skipped);
    }
    for (auto const occurrence : owed) {
        queueOccurrence(schedule, occurrence);
        // After the job, so that a process that ends between the two queues it again, which stores nothing.
        spend(occurrence);
    }
}

void Runner::queueOccurrence(Schedule const& schedule, DateTime occurrence) {
    auto const unfinished = unfinishedOf(schedule);
    bool const spent = schedule.overlap == Overlap::Skip
                           ? !unfinished.empty()
                           : std::ranges::any_of(unfinished, [](JobRecord const& job) { return !job.begun; });
    if (spent) {
        return;
    }
    auto job = scheduledRow(schedule, _host->now());
    job.dedupKey = occurrenceKey(schedule.id, occurrence);
    insertAndTell(job);
}

std::vector<JobRecord> Runner::unfinishedOf(Schedule const& schedule) {
    return _config.store->list({.states = unfinishedStates(), .schedule = schedule.id});
}

/// When a schedule occurs next; empty while it is paused, or when its zone rules fail.
std::optional<DateTime> Runner::nextOf(Schedule const& schedule) {
    auto const state = stateOf(schedule);
    if (state.paused) {
        return std::nullopt;
    }
    try {
        return nextOccurrence(schedule.trigger, state.last, *_zones);
    } catch (std::exception const&) {
        return std::nullopt;
    }
}

Schedule const& Runner::declared(std::string const& scheduleId) const {
    auto const found = std::ranges::find(_config.schedules, scheduleId, &Schedule::id);
    if (found == _config.schedules.end()) {
        refuse("morph.jobs.notFound", "there is no such schedule");
    }
    return *found;
}

ScheduleStatus Runner::statusOf(Schedule const& schedule) {
    auto const next = nextOf(schedule);
    return {.id = schedule.id,
            .modelType = schedule.modelType,
            .actionType = schedule.actionType,
            .principal = schedule.principal,
            .paused = stateOf(schedule).paused,
            .next = next ? ::morph::time::Timestamp{*next} : ::morph::time::Timestamp{}};
}

void Runner::schedules(JobsControl::ScheduleAnswer answer) {
    _strand.postTask([self = shared_from_this(), answer = std::move(answer)] {
        answer(attempt([&] {
            std::vector<ScheduleStatus> all;
            all.reserve(self->_config.schedules.size());
            for (auto const& schedule : self->_config.schedules) {
                all.push_back(self->statusOf(schedule));
            }
            return all;
        }));
    });
}

void Runner::setSchedulePaused(std::string scheduleId, bool paused, JobsControl::ScheduleAnswer answer) {
    _strand.postTask(
        [self = shared_from_this(), scheduleId = std::move(scheduleId), paused, answer = std::move(answer)] {
            answer(attempt([&] {
                auto const& schedule = self->declared(scheduleId);
                auto state = self->stateOf(schedule);
                if (state.paused != paused) {
                    state.paused = paused;
                    if (!paused) {
                        // What fell in the pause was not wanted, so it is not missed.
                        state.last = std::max(state.last, self->_host->now());
                    }
                    self->saveState(std::move(state));
                    self->tellOf(schedule);
                }
                return std::vector{self->statusOf(schedule)};
            }));
            self->wake();
        });
}

void Runner::runSchedule(std::string scheduleId, std::string startedBy, JobsControl::Answer answer) {
    _strand.postTask([self = shared_from_this(), scheduleId = std::move(scheduleId), startedBy = std::move(startedBy),
                      answer = std::move(answer)] {
        answer(attempt([&] {
            auto const& schedule = self->declared(scheduleId);
            if (!self->unfinishedOf(schedule).empty()) {
                refuse("morph.jobs.alreadyRunning", "a job of the schedule has not ended");
            }
            auto job = scheduledRow(schedule, self->_host->now());
            job.startedBy = startedBy;
            self->insertAndTell(job);
            return job;
        }));
        self->wake();
    });
}

void Runner::act(Verb verb, std::string jobId, JobsControl::Answer answer) {
    _strand.postTask([self = shared_from_this(), verb, jobId = std::move(jobId), answer = std::move(answer)] {
        answer(attempt([&] { return self->change(verb, jobId); }));
        self->wake();
    });
}

void Runner::retry(std::string jobId, bool confirmed, JobsControl::Answer answer) {
    _strand.postTask([self = shared_from_this(), jobId = std::move(jobId), confirmed, answer = std::move(answer)] {
        answer(attempt([&] {
            if (!confirmed) {
                if (auto const row = self->change(Verb::Find, jobId); row.mayHaveRun) {
                    throw ::morph::model::ConfirmationRequired{repeatQuestion(row)};
                }
            }
            return self->change(Verb::Retry, jobId);
        }));
        self->wake();
    });
}

void Runner::start(JobRecord job, JobsControl::Answer answer) {
    _strand.postTask([self = shared_from_this(), job = std::move(job), answer = std::move(answer)]() mutable {
        answer(attempt([&] {
            auto const limit = self->_config.maxUnfinishedPerPrincipal;
            if (self->_config.store->count({.principal = job.principal, .states = unfinishedStates()}) >= limit) {
                throw ActionRefusal{"morph.jobs.tooMany",
                                    {{.name = "limit", .value = std::to_string(limit)}},
                                    "the principal has too many unfinished jobs"};
            }
            job.createdAt = self->_host->now();
            job.readyAt = job.createdAt;
            self->insertAndTell(job);
            return job;
        }));
        self->wake();
    });
}

void Runner::list(JobQuery query, Rows answer) {
    _strand.postTask([self = shared_from_this(), query = std::move(query), answer = std::move(answer)] {
        answer(attempt([&] { return self->_config.store->list(query); }));
    });
}

/// Applies a verb and stores the row. What it throws is the verb's answer, and nothing has changed then.
JobRecord Runner::change(Verb verb, std::string const& jobId) {
    auto const active = _active.find(jobId);
    bool const inFlight = active != _active.end();
    auto stored = inFlight ? std::optional{active->second.row} : _config.store->find(jobId);
    if (!stored) {
        refuse("morph.jobs.notFound", "there is no such job");
    }
    JobRecord row = std::move(*stored);
    if (verb == Verb::Find) {
        return row;
    }
    if (verb == Verb::Dismiss) {
        // One whose outcome is not stored yet has not ended.
        if (inFlight || !hasEnded(row.state)) {
            refuse("morph.jobs.unfinished", "the job has not ended");
        }
        // The file first: without its job nothing would ever drop it.
        discardFile(row);
        removeRow(row);
        return row;
    }
    if (!changeRow(verb, row, inFlight)) {
        return row;
    }
    saveAndTell(row, true);
    if (inFlight) {
        active->second.row = row;
        if (verb == Verb::Cancel) {
            active->second.call->stop->request_stop();
        }
    } else if (hasEnded(row.state)) {
        removeSurplus(row.principal);
    }
    return row;
}

/// The verbs that change a row, on @p row alone. Returns whether they did.
bool Runner::changeRow(Verb verb, JobRecord& row, bool inFlight) {
    if (verb == Verb::Retry) {
        retryRow(row, inFlight);
        return true;
    }
    if (hasEnded(row.state)) {
        refuse("morph.jobs.finished", "the job has ended");
    }
    if (verb == Verb::Cancel) {
        if (inFlight) {
            row.requested = Requested::Cancel;
        } else {
            end(row, JobState::Cancelled);
        }
        return true;
    }
    if (verb == Verb::Pause) {
        if (row.state == JobState::Paused || row.requested == Requested::Cancel) {
            return false;
        }
        if (inFlight) {
            row.requested = Requested::Pause;
        } else {
            row.state = JobState::Paused;
        }
        return true;
    }
    if (row.requested == Requested::Pause) {
        row.requested = Requested::Nothing;
        return true;
    }
    if (row.state != JobState::Paused) {
        return false;
    }
    row.state = row.begun ? JobState::Running : JobState::Queued;
    row.readyAt = _host->now();
    return true;
}

void Runner::retryRow(JobRecord& row, bool inFlight) {
    if (inFlight || !hasEnded(row.state)) {
        refuse("morph.jobs.unfinished", "the job has not ended");
    }
    if (row.state != JobState::Failed) {
        refuse("morph.jobs.notFailed", "the job did not fail");
    }
    row.state = JobState::Queued;
    // Not begun, so that it waits for its lane instead of finding itself in it beside another.
    row.begun = false;
    row.attempt = 0;
    row.mayHaveRun = false;
    row.error.reset();
    row.finishedAt = {};
    row.expiresAt = {};
    row.readyAt = _host->now();
}

}  // namespace detail

}  // namespace morph::jobs
