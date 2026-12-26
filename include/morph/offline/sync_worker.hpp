// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

#include "../attributes.hpp"
#include "../core/completion.hpp"
#include "../core/detail/owner_probe.hpp"
#include "../core/executor.hpp"
#include "../core/logger.hpp"
#include "../core/observability.hpp"
#include "../core/profiler.hpp"
#include "offline_queue.hpp"

namespace morph::offline {

/// @brief What one replay attempt actually achieved.
///
/// The distinction that matters is **delivery**, not success: a replay the
/// server refused and a replay the server never saw both leave the item
/// queued, but only the first is evidence about the payload. Charging both to
/// the same retry budget means a run of reconnect flaps dead-letters work that
/// was never offered to anyone — reported to the user as a change that could
/// not be applied, and dropped. See `SyncWorker`'s retry documentation and
/// docs/spec/offline/offline.md.
enum class ReplayOutcome : std::uint8_t {
    /// @brief Delivered and accepted. The item is removed from the queue.
    Succeeded,

    /// @brief Delivered, and the peer refused it. Charges one attempt against
    ///        the retry budget; dead-letters the item once the budget is spent.
    ///        This is what `false` means on the boolean `ReplayFunction`.
    Rejected,

    /// @brief Never reached the peer (the connection was down, or dropped
    ///        before anything was committed). Charges **nothing**: the item
    ///        stays queued with its attempt count untouched, in memory and on
    ///        disk alike. Report this only when the payload demonstrably was
    ///        not acted on — an outcome that is really "I don't know" must be
    ///        `Rejected`, or a genuinely poisonous payload is retried forever.
    Undelivered,
};

/// @brief Aggregated result returned by `SyncWorker::run()`.
struct SyncResult {
    /// @brief Number of items successfully replayed and removed from the queue.
    int successful = 0;

    /// @brief Number of items that were delivered, refused, and left in the
    ///        queue for retry, each having spent one attempt.
    int failed = 0;

    /// @brief Number of items whose replay never reached the peer. They remain
    ///        in the queue with their attempt count unchanged, so they are
    ///        neither progress nor a step towards being dead-lettered. Items
    ///        left queued by this run are `failed + undelivered`.
    int undelivered = 0;

    /// @brief Number of items that exhausted their retry budget and were dropped
    ///        from the queue (handed to the `DeadLetterSink` if one is set,
    ///        otherwise logged via `morph::log::logError`).
    int deadLettered = 0;
};

/// @brief Replays queued actions from an `IOfflineQueue` on reconnect.
///
/// `SyncWorker` drains the queue and calls a caller-supplied replay function
/// for each item. The framework has no knowledge of what "replay" means —
/// that is entirely the caller's domain. Retry semantics are baked in with
/// hard-coded sensible defaults; there are intentionally no setters.
///
/// @par Retry & dead-letter (built-in defaults)
/// - Each item is retried up to **5 cumulative attempts**. The count is seeded
///   from the larger of the drained `QueueItem::attempts` (durable, if the
///   queue persists it) and this worker's own in-memory count, so a queue that
///   overrides `IOfflineQueue::setAttempts()` makes the budget survive a
///   process restart; a queue that does not (the default no-op) keeps the
///   count purely in-memory, exactly as before.
/// - **Only a *delivered* failure spends an attempt.** A replay reporting
///   `ReplayOutcome::Undelivered` leaves the item queued with its count
///   untouched, in memory and on disk alike, so a run of reconnect flaps
///   cannot walk queued work to the dead-letter sink. The boolean
///   `ReplayFunction` cannot express that outcome; a caller that can tell the
///   two apart should use `DetailedReplayFunction`.
/// - After every *charged* failure, the new count is written back through
///   `IOfflineQueue::setAttempts()` (a no-op unless the queue overrides it) so
///   a persisting queue's next `drain()` — this run or after a restart — sees
///   the updated value.
/// - Items that fail their 5th cumulative attempt are dropped from the queue.
///   If a `DeadLetterSink` is set, it is invoked with the exhausted item
///   instead of the default log line; if unset, the item is logged at
///   `morph::log::LogLevel::error`. Either log line, and the one for a sink
///   that throws, names the item by its queue id and payload size only: the
///   payload and the idempotency key never reach the log.
/// - Items that succeed reset their attempt counter implicitly (they're removed).
/// - There is no public knob on the retry cap — if your application needs
///   different retry math, wrap or replace `SyncWorker`. The framework's
///   promise is "obvious, safe defaults that the GUI never has to think about."
///
/// @par Replay contract
/// `DetailedReplayFunction` (three outcomes — prefer it):
/// - `ReplayOutcome::Succeeded`   → removed from the queue.
/// - `ReplayOutcome::Rejected`    → delivered and refused; attempt counter
///                                  incremented; left in queue if under the
///                                  cap, otherwise dropped (dead-lettered).
/// - `ReplayOutcome::Undelivered` → never reached the peer; **nothing is
///                                  charged** and the item stays queued.
///
/// `ReplayFunction` (two outcomes — unchanged for existing callers):
/// - Return `true`  → same as `Succeeded`.
/// - Return `false` → same as `Rejected`. It is deliberately *not* read as
///                    `Undelivered`: every caller written against the boolean
///                    form means "this attempt failed", and silently treating
///                    that as undelivered would retry a poison payload forever.
///
/// Either form:
/// - Throw → treated as `Rejected`. A throw reports failure but not delivery,
///           and an unknown failure has to be charged for the same reason.
///
/// @par One owner
/// A worker belongs to the executor it is given, which must run one task at a
/// time: the coordinator's offline strand (`ReconnectCoordinator::strand()`),
/// or any other strand. Its queue drain, attempt counts and dead-lettering run
/// only in that owner's tasks. `run()` is callable from any thread: on the
/// owner it drains at once; elsewhere it posts the drain to the owner, so two
/// runs never overlap. Its answer is delivered on the executor the caller
/// names, so a caller attaches to it where it already runs. `stop()` is the
/// one cross-thread signal, an atomic.
///
/// The drain calls the queue's synchronous verbs, which answer only on the
/// queue's own owner (see `IOfflineQueue`, "One owner"): give the queue the
/// worker's owner, or the executor that strand runs over.
class SyncWorker {
public:
    /// @brief Callable that attempts to replay a single queued item, reporting
    ///        only success or failure.
    ///
    /// Retained unchanged for existing callers, and `false` keeps meaning
    /// exactly what it always did — `ReplayOutcome::Rejected`, i.e. one attempt
    /// spent. A caller that can tell an undelivered replay from a refused one
    /// should use `DetailedReplayFunction` instead; this overload cannot
    /// express the difference and so cannot avoid the dead-lettering it causes.
    using ReplayFunction = std::function<bool(const std::string& payload)>;

    /// @brief Callable that attempts to replay a single queued item and reports
    ///        what it achieved.
    ///
    /// The three-outcome counterpart of `ReplayFunction`: it is the only form
    /// that can report `ReplayOutcome::Undelivered` and so keep a reconnect
    /// flap from spending the item's retry budget.
    using DetailedReplayFunction = std::function<ReplayOutcome(const std::string& payload)>;

    /// @brief Callable invoked when an item exhausts its retry budget, just
    ///        before it is removed from the queue.
    ///
    /// Receives the exhausted item (payload, idempotencyKey, and its final
    /// cumulative attempt count). If unset, `SyncWorker` keeps the default
    /// behavior: log at `morph::log::LogLevel::error` and drop. A throwing
    /// sink is caught and logged — the item is still removed.
    using DeadLetterSink = std::function<void(const QueueItem& poisoned)>;

    /// @brief Constructs a worker that drains @p queue using @p replay, on
    ///        @p owner.
    /// @param owner          The executor every drain runs on; must run one task
    ///                       at a time (a strand). Borrowed: it must outlive this
    ///                       worker and keep running tasks until it is destroyed.
    /// @param queue          Queue to drain on each `run()` call, belonging to
    ///                       @p owner (or to the executor it runs over).
    ///                       Borrowed, not owned: it must outlive this worker.
    /// @param replay         Function called for each pending item. Stored and
    ///                       invoked for this worker's whole lifetime, so
    ///                       anything the callable refers to must outlive it.
    /// @param deadLetterSink Optional hook invoked with the exhausted item
    ///                       instead of the default log-and-drop path when an
    ///                       item exhausts its retry budget. Default: unset.
    ///                       Retained on the same terms as @p replay.
    SyncWorker(::morph::exec::IExecutor& owner MORPH_LIFETIMEBOUND, IOfflineQueue& queue MORPH_LIFETIMEBOUND,
               ReplayFunction replay MORPH_LIFETIMEBOUND, DeadLetterSink deadLetterSink MORPH_LIFETIMEBOUND = nullptr)
        : SyncWorker{owner, queue,
                     [replay = std::move(replay)](const std::string& payload) {
                         return replay(payload) ? ReplayOutcome::Succeeded : ReplayOutcome::Rejected;
                     },
                     std::move(deadLetterSink)} {}

    /// @brief Constructs a worker that drains @p queue using @p replay, which
    ///        distinguishes an undelivered replay from a rejected one.
    ///
    /// Identical to the overload above except for the replay callable's return
    /// type. Only `ReplayOutcome::Rejected` spends an attempt, so a reconnect
    /// flap that never reached the peer no longer walks queued work towards the
    /// dead-letter sink.
    ///
    /// The two overloads are unambiguous: `ReplayOutcome` is a scoped enum, so
    /// neither return type implicitly converts to the other.
    ///
    /// @param owner          The executor every drain runs on; must run one task
    ///                       at a time (a strand). Borrowed: it must outlive this
    ///                       worker and keep running tasks until it is destroyed.
    /// @param queue          Queue to drain on each `run()` call, belonging to
    ///                       @p owner (or to the executor it runs over).
    ///                       Borrowed, not owned: it must outlive this worker.
    /// @param replay         Function called for each pending item. Stored and
    ///                       invoked for this worker's whole lifetime, so
    ///                       anything the callable refers to must outlive it.
    /// @param deadLetterSink Optional hook invoked with the exhausted item
    ///                       instead of the default log-and-drop path when an
    ///                       item exhausts its retry budget. Default: unset.
    ///                       Retained on the same terms as @p replay.
    SyncWorker(::morph::exec::IExecutor& owner MORPH_LIFETIMEBOUND, IOfflineQueue& queue MORPH_LIFETIMEBOUND,
               DetailedReplayFunction replay MORPH_LIFETIMEBOUND,
               DeadLetterSink deadLetterSink MORPH_LIFETIMEBOUND = nullptr)
        : _owner{owner}, _queue{queue}, _replay{std::move(replay)}, _deadLetterSink{std::move(deadLetterSink)} {}

    /// @brief Drains the queue, replaying each item via the replay function,
    ///        on the owner.
    ///
    /// On the owner the drain runs before this returns; from any other thread
    /// it is posted there, after any drain posted before it. It processes every
    /// pending item, or stops early once `stop()` is signalled.
    ///
    /// If `stop()` was called before the drain starts, the drain does nothing,
    /// resets the stop flag and answers an empty result.
    ///
    /// A posted drain refers to this worker, so the worker must outlive every
    /// drain it has posted: destroy it once every `run()` has settled, or
    /// after its owner is closed.
    ///
    /// @param replyExec Executor the answer is delivered on and the caller
    ///        attaches its callbacks on: the caller's own. Borrowed: it must
    ///        outlive the returned `Completion`.
    /// @return A `Completion` settled on the owner with the counts of
    ///         successful / failed / dead-lettered replays, delivered on
    ///         @p replyExec. If a queue verb (`drain`, `markDone`,
    ///         `setAttempts`) throws, the drain stops there and the
    ///         completion is rejected with that exception; what the drain did
    ///         before it stays done.
    ::morph::async::Completion<SyncResult> run(::morph::exec::IExecutor& replyExec MORPH_LIFETIMEBOUND) {
        auto settleable = ::morph::async::Completion<SyncResult>::makeSettleable(&replyExec);
        if (::morph::exec::runningOn(_owner)) {
            settleWithDrain(settleable.second);
            return std::move(settleable.first);
        }
        _owner.post([this, promise = std::make_shared<::morph::async::Completion<SyncResult>::Promise>(
                               std::move(settleable.second))] { settleWithDrain(*promise); });
        return std::move(settleable.first);
    }

    /// @brief Signals an in-progress drain to stop after the current item.
    ///
    /// Callable from any thread. The drain clears the flag at its start, so
    /// stopping is one-shot — but a `stop()` that lands *during* a drain leaves
    /// the flag set on return, so the next drain takes its early-out and drains
    /// nothing; work resumes only on the drain after that.
    void stop() { _stopped.store(true); }

private:
    /// @brief Runs the drain and settles @p promise with its result, or with
    ///        the exception a queue verb threw. On the owner.
    ///
    /// The replay function and the dead-letter sink are guarded inside the
    /// drain; the queue's verbs are not, and the shipped queues throw from
    /// them on a failed write. Without this, that exception would leave the
    /// task with the promise unsettled, and the caller would wait for ever.
    /// @param promise The promise of the `run()` being answered.
    void settleWithDrain(::morph::async::Completion<SyncResult>::Promise& promise) {
        try {
            promise.resolve(drainHere());
        } catch (...) {
            promise.reject(std::current_exception());
        }
    }

    /// @brief The drain itself. On the owner.
    /// @return Counts of successful / failed / dead-lettered replays.
    SyncResult drainHere() {
        MORPH_ZONE("SyncWorker::drain");
        ::morph::exec::detail::noteOwner("SyncWorker::run", _owner.coreExecutor(), ::morph::exec::runningOn(_owner));
        bool const wasStoppedBeforeRun = _stopped.exchange(false);
        SyncResult result;
        if (wasStoppedBeforeRun) {
            return result;
        }

        auto items = _queue.drain();
        ::morph::observe::detail::emitMetric(::morph::observe::Metric::queueDepth, static_cast<double>(items.size()));
        for (auto& item : items) {
            if (_stopped.load()) {
                break;
            }
            if (std::max(item.attempts, spentAttempts(item.id)) >= kMaxAttempts) {
                // Its budget was spent by an earlier drain that could not remove it. Another replay could apply a
                // write the host has been told is lost.
                deadLetter(item, std::max(item.attempts, spentAttempts(item.id)));
                ++result.deadLettered;
                continue;
            }
            MORPH_ZONE("SyncWorker::replay");
            ReplayOutcome outcome = ReplayOutcome::Rejected;
            try {
                outcome = _replay(item.payload);
            } catch (...) {
                // A throw says the replay failed but not whether it was
                // delivered, and "I don't know" has to be charged: treating an
                // unknown failure as undelivered would retry a genuinely
                // poisonous payload forever. Same reading `false` has always
                // had on the boolean overload.
                outcome = ReplayOutcome::Rejected;
            }
            if (outcome == ReplayOutcome::Succeeded) {
                _queue.markDone(item.id);
                _attempts.erase(item.id);
                ++result.successful;
                continue;
            }
            if (outcome == ReplayOutcome::Undelivered) {
                // Nothing reached the peer, so there is no evidence about this
                // payload and nothing to charge. Deliberately touches neither
                // `_attempts` nor `setAttempts()`: the budget is durable, so
                // leaving the in-memory count alone while advancing the
                // persisted one would still walk the item towards the
                // dead-letter sink across a restart.
                ++result.undelivered;
                continue;
            }
            // The effective count is the larger of the persisted item.attempts
            // (0 unless the queue overrides setAttempts) and this worker's own
            // in-memory count, so a durable queue's cross-restart count is
            // never regressed by a fresh (empty) in-memory map.
            auto& counter = _attempts[item.id];
            counter = std::max(counter, item.attempts);
            ++counter;
            _queue.setAttempts(item.id, counter);
            if (counter >= kMaxAttempts) {
                deadLetter(item, counter);
                ++result.deadLettered;
            } else {
                ++result.failed;
            }
        }
        return result;
    }

    // How often this worker has charged the item, whatever the queue persisted.
    [[nodiscard]] uint32_t spentAttempts(uint64_t itemId) const {
        auto const found = _attempts.find(itemId);
        return found == _attempts.end() ? 0 : found->second;
    }

    // Hands an item whose budget is spent to the sink, then removes it. A removal that throws leaves the item queued
    // with its count, and the next drain comes straight back here.
    void deadLetter(const QueueItem& item, uint32_t attempts) {
        if (_deadLetterSink) {
            QueueItem poisoned = item;
            poisoned.attempts = attempts;
            try {
                _deadLetterSink(poisoned);
            } catch (...) {
                // Neither the payload nor the sink's exception text, which may quote it, is logged.
                ::morph::log::logError("[sync_worker] dead-letter sink threw while handling " + describeItem(item));
            }
        } else {
            ::morph::log::logError("[sync_worker] " + describeItem(item) + " dead-lettered after " +
                                   std::to_string(kMaxAttempts) + " failed attempts");
        }
        _queue.markDone(item.id);
        _attempts.erase(item.id);
    }

    /// @brief Cap on per-item cumulative retry attempts. Intentionally
    ///        hard-coded — see class docs.
    static constexpr uint32_t kMaxAttempts = 5;

    // How a dead-letter log line names an item: its queue id and payload size, never the payload or its
    // idempotency key. A queue holds what the user wrote, and a log is read more widely and kept longer.
    [[nodiscard]] static std::string describeItem(const QueueItem& item) {
        return "item " + std::to_string(item.id) + " (" + std::to_string(item.payload.size()) + " bytes)";
    }

    ::morph::exec::IExecutor& _owner;
    IOfflineQueue& _queue;
    // Always the three-outcome form: the boolean constructor adapts into it, so
    // `run()` has exactly one contract to implement rather than two.
    DetailedReplayFunction _replay;
    DeadLetterSink _deadLetterSink;
    std::atomic<bool> _stopped{false};
    std::unordered_map<uint64_t, uint32_t> _attempts;
};

}  // namespace morph::offline
