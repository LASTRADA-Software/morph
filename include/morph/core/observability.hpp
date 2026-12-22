// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/export.hpp>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>

// With `MORPH_OBSERVABILITY_DISABLED` defined (CMake option
// `MORPH_ENABLE_OBSERVABILITY=OFF`, which defines it publicly on the `morph`
// target), the process-wide state does not exist: `detail::emitMetric`,
// `detail::beginSpan` and `detail::endSpan` do nothing, `metricsEnabled()` is
// the constant `false`, and the sink setters and `ScopedObserveOverride` refuse
// to compile. Every translation unit of a program must agree on the macro, as
// it changes what these inline functions are.

namespace morph::observe {

/// @brief Kinds of metric observation the framework's hot paths can emit.
enum class Metric : std::uint8_t {
    /// @brief One dispatch's wall time in milliseconds (model strand).
    executeLatencyMs,
    /// @brief Gauge: concurrent in-flight executes.
    executeInFlight,
    /// @brief Counter: executes that resolved via an error path.
    executeErrors,
    /// @brief Counter: register calls.
    registerCount,
    /// @brief Counter: deregister calls.
    deregisterCount,
    /// @brief Gauge: `IOfflineQueue` pending items at drain.
    queueDepth,
    /// @brief Counter: `ReconnectCoordinator::onOnline` `tryReconnect` attempts.
    reconnectAttempts,
    /// @brief Counter, tagged by outcome: `ReconnectCoordinator::onOnline` results.
    reconnectOutcome,
    /// @brief Counter: an `IOfflineQueue::enqueue()` call rejected because the
    ///        queue was at its configured `maxDepth()`.
    queueOverflow,
    /// @brief Counter: an envelope handed to `RemoteServer::post` dropped
    ///        because it exceeds `wire::kMaxEnvelopeBytes`.
    eventOversize,
    /// @brief Counter, tagged `reason` (a `RefusalReason`): an execute refused
    ///        before it was posted to its model's strand.
    executeRefused,
    /// @brief One admitted execute's wait in milliseconds, from admission to
    ///        the moment it holds its instance's action gate.
    executeWaitMs,
    /// @brief How many connections one fan-out of changes is addressed to,
    ///        after their watches are re-authorised; `0` when none is.
    fanOutRecipients,
};

/// @brief Why an execute was refused before it reached its model's strand: the
///        `reason` tag of `Metric::executeRefused`.
///
/// A closed set. A refusal that is none of these is not counted as the nearest
/// one; adding a reason adds an enumerator here and a name in `refusalReasonName`.
enum class RefusalReason : std::uint8_t {
    /// @brief The server has begun shutting down (`err "server shutting down"`).
    shuttingDown,
    /// @brief `LimitPolicy::maxInFlightExecutes` was reached (`err "server busy"`).
    busy,
    /// @brief The authorizer refused the action type or the instance (`err "unauthorized"`).
    unauthorized,
    /// @brief No live model has the execute's id (`err "model not found"`).
    modelNotFound,
    /// @brief `PayloadCompleteness::RequireDeclaredFields` found a required field
    ///        missing from the body.
    payloadIncomplete,
    /// @brief Admission threw, for example out of an authorizer hook; the reply
    ///        is the `err` the exception becomes.
    admissionFailed,
    /// @brief The envelope's model and action type are not a registered pair
    ///        for the instance's own type (`err "unknown action: <model>/<action>"`).
    unknownAction,
};

/// @brief The `reason` tag value of @p reason, the enumerator's own name.
/// @param reason A refusal reason.
/// @return Its name, such as `"busy"`; `"?"` only for a value outside the enum.
[[nodiscard]] constexpr std::string_view refusalReasonName(RefusalReason reason) noexcept {
    switch (reason) {
        case RefusalReason::shuttingDown:
            return "shuttingDown";
        case RefusalReason::busy:
            return "busy";
        case RefusalReason::unauthorized:
            return "unauthorized";
        case RefusalReason::modelNotFound:
            return "modelNotFound";
        case RefusalReason::payloadIncomplete:
            return "payloadIncomplete";
        case RefusalReason::admissionFailed:
            return "admissionFailed";
        case RefusalReason::unknownAction:
            return "unknownAction";
        default:
            // Reached only by a value cast from outside the enum; every enumerator has its case above.
            return "?";
    }
}

/// @brief One metric observation delivered to the installed `MetricSink`.
struct MetricEvent {
    /// @brief Which metric this observation is for.
    Metric metric;
    /// @brief The observed value (a duration, a count, or a gauge level).
    double value;
    /// @brief Dimensions for this observation (e.g. `modelType`, `actionType`,
    ///        `outcome`), without baking them into `Metric` itself. Empty for
    ///        metrics that carry no dimensions.
    std::span<const std::pair<std::string_view, std::string_view>> tags;
};

/// @brief Sink signature for metric observations. Installed once via `setMetricSink`.
using MetricSink = std::function<void(const MetricEvent&)>;

/// @brief Opaque identifier for one trace span, returned by `TraceSink::beginSpan`.
///
/// The value `0` is reserved as the "no span" sentinel: `detail::beginSpan`
/// returns it when no trace sink is installed, and `detail::endSpan` treats it
/// as a no-op, so call sites never need to branch on whether tracing is enabled.
using SpanId = std::uint64_t;

/// @brief Host-supplied hooks bracketing one dispatch, for distributed tracing.
///
/// Both members must be set for the sink to take effect (see `setTraceSink`) —
/// a sink with only one of the two is treated as not installed.
struct TraceSink {
    /// @brief Called when an execute begins dispatch (on the model strand).
    ///
    /// @p requestId is `Context::requestId` (`session.hpp`), the caller's
    /// correlation id (empty if unset). Returns a `SpanId` the framework passes
    /// back to `endSpan`.
    std::function<SpanId(std::string_view requestId, std::string_view modelType, std::string_view actionType)>
        beginSpan;
    /// @brief Called when the dispatch resolves. @p ok is `true` for a
    ///        successful (`ok`/resolved-value) outcome, `false` for an error.
    std::function<void(SpanId spanId, bool ok)> endSpan;
};

#ifndef MORPH_OBSERVABILITY_DISABLED

namespace detail {

/// @brief One replaceable sink that many threads reach at once.
///
/// Every emit has to make sure that the sink it calls is not destroyed
/// meanwhile, so it must write somewhere: a lock and a reference count. With one
/// of each, all emitting threads write the same two cache lines, and a model's
/// strand waits for every other model's metrics. So the sink is held
/// `kShards` times, each with a lock and a reference count of its own, and a
/// thread uses one of them for as long as it lives. The holders share one sink
/// object.
///
/// Installing goes through all shards, so it is the slow side: hosts do it at
/// startup, and emitting is the hot path.
/// @tparam Sink The sink type, `MetricSink` or `TraceSink`.
template <typename Sink>
class SinkSlot {
public:
    /// How many independent holders of the sink there are. Threads are spread
    /// over them in turn, so up to this many threads emit without sharing a
    /// cache line.
    static constexpr std::size_t kShards = 16;

    /// @brief Replaces the sink; a null @p sink removes it.
    ///
    /// When this returns, every emit that starts afterwards reaches @p sink. An
    /// emit that runs at the same time reaches either. The replaced sink is
    /// released after every lock is, so its destructor may emit or install.
    /// @param sink The new sink, or null.
    void install(std::shared_ptr<const Sink> const& sink) {
        // Declared before the lock: what it receives is destroyed after the lock is released.
        std::array<std::shared_ptr<const Sink>, kShards> held;
        bool const enabled = sink != nullptr;
        if (enabled) {
            // All allocated before the first shard changes, so a throw leaves the old sink in place.
            for (auto& share : held) {
                auto holder = std::make_shared<const Holder>(Holder{.sink = sink, .pad = {}});
                auto const* const target = holder->sink.get();
                share = std::shared_ptr<const Sink>{std::move(holder), target};
            }
        }
        // One installer at a time, or two could each win some of the shards.
        std::scoped_lock const installing{_installMtx};
        for (std::size_t i = 0; i < kShards; ++i) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index, cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): i < kShards
            auto& shard = _shards[i];
            std::scoped_lock const lock{shard.mtx};
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index, cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): i < kShards
            shard.sink.swap(held[i]);
        }
        _enabled.store(enabled, std::memory_order_relaxed);
    }

    /// @brief The installed sink, kept alive for as long as the result is held.
    ///
    /// One relaxed load, and nothing written, when no sink is installed.
    /// @return The sink, or null when there is none.
    [[nodiscard]] std::shared_ptr<const Sink> acquire() const {
        if (!enabled()) {
            return nullptr;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index, cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): the index is taken modulo kShards
        auto const& shard = _shards[shardOfThisThread()];
        std::scoped_lock const lock{shard.mtx};
        return shard.sink;
    }

    /// @brief Whether a sink is installed: one relaxed load.
    /// @return `true` if so.
    [[nodiscard]] bool enabled() const noexcept { return _enabled.load(std::memory_order_relaxed); }

private:
    static constexpr std::size_t kCacheLine = 64;

    // What one shard's reference count belongs to. The padding keeps two counts off one cache line when the holders
    // are allocated side by side.
    struct Holder {
        std::shared_ptr<const Sink> sink;
        std::array<std::byte, kCacheLine> pad;
    };

    struct Shard {
        mutable std::mutex mtx;
        std::shared_ptr<const Sink> sink;
        std::array<std::byte, kCacheLine> pad{};
    };

    // Threads take the shards in turn. A hash of the thread's id could put two busy threads on one shard while others
    // stay unused.
    static std::size_t shardOfThisThread() noexcept {
        static std::atomic<std::size_t> next{0};
        thread_local std::size_t const mine = next.fetch_add(1, std::memory_order_relaxed) % kShards;
        return mine;
    }

    std::array<Shard, kShards> _shards;
    std::atomic<bool> _enabled{false};
    std::mutex _installMtx;
};

/// @brief Process-wide observability state: the metric sink and the trace
///        sink, independent of each other and of `morph::log`'s state.
struct ObserveState {
    /// @brief The metric sink. Default: none.
    SinkSlot<MetricSink> metrics;
    /// @brief The trace sink. Default: none. Installed only with both of its
    ///        callbacks set.
    SinkSlot<TraceSink> trace;
};

/// @brief Returns the process-wide `ObserveState` singleton (Meyers singleton,
///        thread-safe first-use construction — mirrors `morph::log::detail::logState`).
MORPH_API ObserveState& observeState();

/// @brief Emits @p metric if a sink is installed; a single relaxed atomic load
///        (no mutex, no `MetricEvent` construction) if not.
///
/// @par Why the sink runs outside the lock, inside a `catch (...)`
/// Both properties are load-bearing, because a `MetricSink` is host code the
/// framework calls from its hot paths:
///
/// - **Outside the lock.** `std::mutex` is not recursive, so a sink that emits a
///   metric of its own, or reinstalls itself via `setMetricSink`, would deadlock
///   against the very mutex its caller holds. `SinkSlot::acquire` hands out a
///   counted reference (not a copy of the `std::function`) and releases its lock
///   before the call. The reference is also what keeps a sink that is replaced
///   during the call alive until the call returns.
/// - **Inside `catch (...)`.** A throwing sink must not escape into the
///   framework. `LocalBackend::execute` brackets each dispatch with `beginSpan`
///   / `emitMetric` / `endSpan` and settles the caller's `Completion` *after*
///   them, precisely so a completion callback cannot observe the dispatch as
///   finished before its metrics land. An exception thrown out of instrumentation
///   would therefore skip `setValue`/`setException` entirely and be swallowed by
///   the strand's catch-and-log (`LoggedTask`), leaving that `Completion` unsettled
///   forever — a hung caller with neither a value nor an error, caused by a bug
///   in a metrics callback.
///
/// A sink that throws is otherwise ignored: observability is not permitted to
/// change program behavior, and reporting the failure through `morph::log` would
/// invite the same re-entrancy this function exists to tolerate.
///
/// @param metric Which metric this observation is for.
/// @param value  The observed value.
/// @param tags   Dimensions for this observation; empty by default.
inline void emitMetric(Metric metric, double value,
                       std::span<const std::pair<std::string_view, std::string_view>> tags = {}) {
    auto const& slot = observeState().metrics;
    // Checked here as well as in `acquire`, so that without a sink nothing but this load is left in the caller.
    if (!slot.enabled()) {
        return;
    }
    // Null only when the sink is removed between the two reads.
    auto const sink = slot.acquire();
    if (!sink) {
        return;
    }
    try {
        (*sink)(MetricEvent{.metric = metric, .value = value, .tags = tags});
    } catch (...) {  // NOLINT(bugprone-empty-catch)
    }
}

/// @brief Begins a span if a trace sink is installed; returns the `SpanId{0}`
///        sentinel (no mutex, no sink call) if not.
///
/// @param requestId  Caller's correlation id (`Context::requestId`); may be empty.
/// @param modelType  Target model type id.
/// @param actionType Target action type id.
/// @return A `SpanId` to pass to `endSpan`, or `0` if tracing is disabled.
[[nodiscard]] inline SpanId beginSpan(std::string_view requestId, std::string_view modelType,
                                      std::string_view actionType) {
    auto const& slot = observeState().trace;
    // As in `emitMetric`.
    if (!slot.enabled()) {
        return SpanId{0};
    }
    auto const sink = slot.acquire();
    if (!sink) {
        return SpanId{0};
    }
    // Invoked outside the lock and inside catch(...) for the same two reasons
    // documented on `emitMetric`. A sink that throws yields the "no span"
    // sentinel, which every call site already handles.
    try {
        return sink->beginSpan(requestId, modelType, actionType);
    } catch (...) {
        return SpanId{0};
    }
}

/// @brief Ends the span @p id. No-op if @p id is the sentinel `0` (tracing was
///        disabled when the matching `beginSpan` ran) or no trace sink is installed.
///
/// @param id Span id returned by the matching `beginSpan` call.
/// @param ok `true` if the dispatch resolved successfully, `false` on error.
inline void endSpan(SpanId id, bool ok) {
    if (id == 0) {
        return;
    }
    auto const sink = observeState().trace.acquire();
    if (!sink) {
        return;
    }
    // Outside the lock, inside catch(...) — see `emitMetric`.
    try {
        sink->endSpan(id, ok);
    } catch (...) {  // NOLINT(bugprone-empty-catch)
    }
}

/// @brief Counts one refused execute: `Metric::executeRefused`, tagged with @p reason.
///
/// Only the reason is a tag. A refused call's model and action type are the
/// client's claim, not yet checked against anything registered, so as tags
/// they would let a client create a new series per request.
/// A refusal path calls it just before replying, so it must not throw:
/// failing to take a shard's lock is ignored like a throwing sink.
/// @param reason Why the execute was refused.
inline void emitRefusal(RefusalReason reason) noexcept {
    if (!observeState().metrics.enabled()) {
        return;
    }
    std::array<std::pair<std::string_view, std::string_view>, 1> const tags{{{"reason", refusalReasonName(reason)}}};
    try {
        emitMetric(Metric::executeRefused, 1.0, tags);
    } catch (...) {  // NOLINT(bugprone-empty-catch)
    }
}

}  // namespace detail

#else  // MORPH_OBSERVABILITY_DISABLED

namespace detail {

/// @brief Compiled out: observability is disabled for this build.
inline void emitRefusal(RefusalReason /*reason*/) noexcept {}

/// @brief Compiled out: observability is disabled for this build, so nothing is
///        emitted and nothing is evaluated at the call site beyond its arguments.
inline void emitMetric(Metric /*metric*/, double /*value*/,
                       std::span<const std::pair<std::string_view, std::string_view>> /*tags*/ = {}) noexcept {}

/// @brief Compiled out: tracing is disabled for this build.
/// @return The `SpanId{0}` sentinel, always.
[[nodiscard]] inline SpanId beginSpan(std::string_view /*requestId*/, std::string_view /*modelType*/,
                                      std::string_view /*actionType*/) noexcept {
    return SpanId{0};
}

/// @brief Compiled out: tracing is disabled for this build.
inline void endSpan(SpanId /*id*/, bool /*ok*/) noexcept {}

}  // namespace detail

#endif  // MORPH_OBSERVABILITY_DISABLED

// ── Configuration ─────────────────────────────────────────────────────────────

#ifndef MORPH_OBSERVABILITY_DISABLED

/// @brief Installs the process-wide metric sink.
///
/// Thread-safe, and callable from inside a sink. Pass `nullptr` (or a
/// default-constructed `MetricSink`) to disable metrics again.
///
/// The replaced sink is destroyed once this call has taken it out of use and the
/// last call into it has returned, whichever is later, on the thread that does
/// the later of the two and with no lock held. A thread that has not emitted
/// since does not keep it alive.
/// @param sink New sink, or an empty `MetricSink` to disable.
inline void setMetricSink(MetricSink sink) {
    std::shared_ptr<const MetricSink> held;
    if (sink) {
        held = std::make_shared<MetricSink>(std::move(sink));
    }
    detail::observeState().metrics.install(held);
}

/// @brief Lock-free "is a metric sink installed?" check for the hot path.
/// @return `true` if a non-null sink is currently installed.
[[nodiscard]] inline bool metricsEnabled() noexcept { return detail::observeState().metrics.enabled(); }

#else  // MORPH_OBSERVABILITY_DISABLED

/// @brief Refused: observability is compiled out of this build
///        (`MORPH_ENABLE_OBSERVABILITY=OFF`), so a sink would never be called.
///
/// A template, so the refusal is a compile error at the call site that names
/// the option instead of a sink that silently receives nothing.
/// @tparam Sink Whatever the call passes; never usable.
template <typename Sink = MetricSink>
void setMetricSink(Sink /*sink*/) {
    static_assert(sizeof(Sink) == 0, "observability is compiled out (MORPH_ENABLE_OBSERVABILITY=OFF)");
}

/// @brief Compiled out: no metric sink can be installed, so none is.
/// @return `false`, a constant, so a branch on it is removed.
[[nodiscard]] constexpr bool metricsEnabled() noexcept { return false; }

#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED

/// @brief Installs the process-wide trace sink.
///
/// Thread-safe, and callable from inside a sink. Both `TraceSink::beginSpan` and
/// `TraceSink::endSpan` must be set for tracing to take effect — a sink with
/// only one of the two behaves as if no sink were installed (`detail::beginSpan`
/// keeps returning the `0` sentinel). Pass a default-constructed `TraceSink{}`
/// to disable tracing again. The replaced sink is destroyed as `setMetricSink`
/// describes.
/// @param sink New trace sink, or `TraceSink{}` to disable.
inline void setTraceSink(TraceSink sink) {
    bool const complete = static_cast<bool>(sink.beginSpan) && static_cast<bool>(sink.endSpan);
    std::shared_ptr<const TraceSink> held;
    if (complete) {
        held = std::make_shared<TraceSink>(std::move(sink));
    }
    detail::observeState().trace.install(held);
}

// ── Scoped override (test fixture) ────────────────────────────────────────────

/// @brief RAII helper that snapshots the global metric and trace sinks and
///        restores them in the destructor.
///
/// Mirrors `morph::log::ScopedLoggerOverride`'s snapshot-only constructor:
/// designed for tests that install their own sink(s) mid-test via
/// `setMetricSink()` / `setTraceSink()` and want automatic restoration, so a
/// custom sink never leaks into a later test case. Because both sinks are
/// *global* state, tests using this guard must run serially — the same
/// constraint `ScopedLoggerOverride` documents.
class ScopedObserveOverride {
public:
    /// @brief Snapshots the current metric and trace sinks without changing them.
    ScopedObserveOverride() {
        auto const& state = detail::observeState();
        if (auto const metrics = state.metrics.acquire()) {
            _savedMetricSink = *metrics;
        }
        if (auto const trace = state.trace.acquire()) {
            _savedTraceSink = *trace;
        }
    }

    /// @brief Restores the saved metric and trace sinks.
    ~ScopedObserveOverride() {
        setMetricSink(std::move(_savedMetricSink));
        setTraceSink(std::move(_savedTraceSink));
    }

    ScopedObserveOverride(const ScopedObserveOverride&) = delete;
    ScopedObserveOverride& operator=(const ScopedObserveOverride&) = delete;
    ScopedObserveOverride(ScopedObserveOverride&&) = delete;
    ScopedObserveOverride& operator=(ScopedObserveOverride&&) = delete;

private:
    MetricSink _savedMetricSink;
    TraceSink _savedTraceSink;
};

#else  // MORPH_OBSERVABILITY_DISABLED

/// @brief Refused: observability is compiled out of this build
///        (`MORPH_ENABLE_OBSERVABILITY=OFF`), so a sink would never be called.
///
/// A template, like `setMetricSink` in this configuration: the refusal is a
/// compile error at the call site that names the option.
/// @tparam Sink Whatever the call passes; never usable.
template <typename Sink = TraceSink>
void setTraceSink(Sink /*sink*/) {
    static_assert(sizeof(Sink) == 0, "observability is compiled out (MORPH_ENABLE_OBSERVABILITY=OFF)");
}

/// @brief Refused: there are no sinks to snapshot and restore in this build.
///
/// Declaring one is a compile error that names the option, as installing a
/// sink is.
class ScopedObserveOverride {
public:
    /// @brief Refused at the point of use.
    /// @tparam Guard Always `ScopedObserveOverride`; the dependent type that
    ///         lets the refusal fire only when a guard is constructed.
    template <typename Guard = ScopedObserveOverride>
    ScopedObserveOverride() {
        static_assert(sizeof(Guard) == 0, "observability is compiled out (MORPH_ENABLE_OBSERVABILITY=OFF)");
    }
};

#endif  // MORPH_OBSERVABILITY_DISABLED

}  // namespace morph::observe
