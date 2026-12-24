# The `morph::observe` observability seam — design

`morph::observe` is a lightweight, injectable metrics/trace seam modelled on
`morph::log`'s replaceable-sink pattern ([logger.md](logger.md)). A host
installs a `MetricSink` and/or a `TraceSink` once at startup; the framework's
hot paths — `RemoteServer` dispatch/register/deregister, `LocalBackend`
dispatch/register/deregister, `SyncWorker::run()`, and
`ReconnectCoordinator::onOnline()` — feed them. With no sink installed, every
call site rejects behind a single relaxed atomic load and constructs nothing:
an unconfigured build has zero observability overhead and behaves exactly as
if the seam did not exist. `RemoteServer` additionally exposes a
`health()` readiness query and `ServerConfig::healthHandler`.

## Contents

- [Metrics](#metrics)
- [Tracing](#tracing)
- [Health / readiness](#health--readiness)
- [Call sites](#call-sites)
- [Compile-time switch](#compile-time-switch)
- [Thread safety](#thread-safety)
- [API reference](#api-reference)
- [Design decisions](#design-decisions)
- [Limitations](#limitations)
- [Cross-references](#cross-references)

## Metrics

`Metric` is a closed `enum class` of thirteen observation kinds:

| Enumerator | Kind | Meaning |
|---|---|---|
| `executeLatencyMs` | value | One dispatch's wall time in milliseconds (model strand). |
| `executeInFlight` | gauge | Concurrent in-flight executes. |
| `executeErrors` | counter | Executes that resolved via an error path. |
| `registerCount` | counter | `register` calls (attempted, not just successful). |
| `deregisterCount` | counter | `deregister` calls. |
| `queueDepth` | gauge | `IOfflineQueue` pending items at the start of a `SyncWorker::run()`. |
| `reconnectAttempts` | counter | `ReconnectCoordinator::onOnline`'s `tryReconnect` attempts. |
| `reconnectOutcome` | counter | One per `onOnline()` call, tagged by outcome. |
| `queueOverflow` | counter | An `IOfflineQueue::enqueue()` call rejected because the queue was at its configured `maxDepth()` (see [offline.md](../offline/offline.md)). |
| `eventOversize` | counter | An envelope handed to `RemoteServer::post` dropped, unsent, because it exceeds `wire::kMaxEnvelopeBytes` (see [backend.md](backend.md), "Writing to a connection"). |
| `executeRefused` | counter | An `execute` refused before it was posted to its model's strand, tagged `reason`. See [Refusals](#refusals). |
| `executeWaitMs` | value | One admitted execute's wait in milliseconds: from admission (its in-flight slot reserved) to the moment it holds its instance's action gate, on the model's strand. Tagged `modelType`, `actionType`. |
| `fanOutRecipients` | value | How many connections one fan-out of changes is addressed to, after their watches are re-authorised; `0` when none is. One sample per fan-out. |

Each observation is a `MetricEvent{metric, value, tags}`; `tags` is a
`std::span<const std::pair<std::string_view, std::string_view>>` carrying
dimensions (`modelType`, `actionType`, `outcome`, …) without baking them into
the enum. `setMetricSink(MetricSink)` installs the process-wide sink (a
`std::function<void(const MetricEvent&)>`, thread-safe mutex-guarded swap,
exactly like `morph::log::setLogger`); `metricsEnabled()` is the lock-free
`[[nodiscard]] bool` hot-path check, backed by a relaxed `std::atomic<bool>`
set whenever a non-null sink is installed. `setMetricSink(nullptr)` disables
metrics again.

### Refusals

`executeRefused` counts the executes that never reached a model's strand. It
is separate from `executeErrors`, which counts only executes that ran there
and failed: a refused call must never be counted by both, and a call that
reached the strand must never be counted by `executeRefused`. Each refusal
must be counted exactly once, before its `err` reply is sent, so a caller that
has seen the reply finds the count already raised.

Its one tag is `reason`, whose value is `refusalReasonName(RefusalReason)`.
`RefusalReason` is a closed set; a refusal that is none of these must not be
counted as the nearest one, and a new refusal path needs a new enumerator:

| `reason` | Where | Reply |
|---|---|---|
| `shuttingDown` | `RemoteServer::dispatchEnvelope`, an `execute` envelope after `beginShutdown()`; `dispatchExecute`, an `executeWithOrigin` call after it | `err "server shutting down"` |
| `busy` | `dispatchExecute`, `LimitPolicy::maxInFlightExecutes` reached | `err "server busy"` |
| `unauthorized` | `dispatchExecute`, the type-level `admit` or the per-instance `authorizeInstance` refused | `err "unauthorized"` |
| `modelNotFound` | `dispatchExecute`, no live model has the id; `LocalBackend::executeInto`, likewise | `err "model not found"`; locally the completion fails with `model not found: id=<n>` |
| `payloadIncomplete` | `dispatchExecute`, `PayloadCompleteness::RequireDeclaredFields` found a required field missing | `err "payload missing required field(s): …"` |
| `admissionFailed` | `dispatchExecute`, admission threw (an authorizer hook, the payload check, an allocation) | the `err` the exception becomes |
| `unknownAction` | `dispatchExecute`, the envelope's `modelType`/`actionType` is not a registered pair, or is one registered for another model type than the instance's | `err "unknown action: <modelType>/<actionType>"` |

`refusalReasonName` returns `"?"` only for a value cast from outside the
enum; no framework path emits it.

The model and action type of a refused call are not tags. They are the
client's claim, not yet matched against anything registered, so as tags they
would let a client create one series per request; the reason alone has seven
values. An admitted execute's `modelType` and `actionType` tags
(`executeLatencyMs`, `executeErrors`, `executeWaitMs`) are bounded: admission
refuses a pair that is not registered for the instance's own type
(`unknownAction`), so those tags only ever name registered types and
actions. A deregister, a register or any other kind refused is not an execute
and is not counted here.

## Tracing

Tracing reuses `Context::requestId` ([session.md](../session/session.md)) as
the correlation id. `TraceSink` has two members:

```cpp
struct TraceSink {
    std::function<SpanId(std::string_view requestId, std::string_view modelType,
                         std::string_view actionType)> beginSpan;
    std::function<void(SpanId, bool ok)> endSpan;
};
```

`SpanId` is a `std::uint64_t`; `0` is a reserved "no span" sentinel. Both
`beginSpan` and `endSpan` must be set for `setTraceSink` to enable tracing — a
sink with only one of the two behaves as if none were installed, and the
internal `beginSpan` helper keeps returning `0`. Call sites unconditionally
call `beginSpan(...)` at the start of a dispatch and `endSpan(id, ok)` at the
end; when tracing is disabled (or `id == 0`), both are single cheap checks
that touch neither a mutex nor the trace sink.

## Health / readiness

`RemoteServer` ([backend.md](backend.md)) exposes:

```cpp
struct HealthStatus {
    bool ready;
    std::size_t liveModels;
    std::size_t inFlight;
};

[[nodiscard]] morph::async::Completion<HealthStatus> health(morph::exec::IExecutor& replyExec);
// ServerConfig::healthHandler — std::function<void(const HealthStatus&)>
```

`health(replyExec)` is answered on the server strand, where the model registry
and the in-flight count live, and delivered on `replyExec`, the executor the
caller attaches from: `liveModels` from the registry, `inFlight` from the
in-flight count — the same count `LimitPolicy::maxInFlightExecutes` enforces,
the `executeInFlight` metric reports, and `RemoteServer::drainedWithin()` waits
on (see [Thread safety](#thread-safety) and [backend.md](backend.md#graceful-shutdown-beginshutdown--drainedwithin)):
one count, four consumers, never double-counted. `ServerConfig::healthHandler`,
given at construction, is called once from the constructor with the initial
snapshot (so a subscriber never has to wait for a transition to see a
baseline) and again, on the server strand, on any subsequent readiness
change. `ready` starts `true` and is flipped to `false`,
once and for good, by `RemoteServer::beginShutdown()` — there is no
un-shutdown, so once a server has begun shutting down `ready` stays `false`
for the rest of its lifetime. `morph` does not embed an HTTP health endpoint;
a deployment's transport (e.g. `QtWebSocketServer`) is expected to expose
`health()` over whatever probe protocol it serves.

## Call sites

| Site | Metrics emitted | Trace hook |
|---|---|---|
| `RemoteServer::dispatchEnvelope`'s `register` branch | `registerCount` | — |
| `RemoteServer::dispatchEnvelope`'s `deregister` branch | `deregisterCount` | — |
| `RemoteServer::dispatchExecute` (admission) and `executeFinished` (reply sent) | `executeInFlight` (on admit and again when the reply is delivered) | — |
| `RemoteServer::startRemote`, `startTaskRemote` / `finishRemote`, on the model's strand | `executeLatencyMs`, `executeErrors` | `beginSpan` once the call holds its instance's action gate, `endSpan` when it finishes |
| `LocalBackend::registerModel`, `LocalBackend::bindNow` | `registerCount` | — |
| `LocalBackend::deregisterModel` | `deregisterCount` | — |
| `LocalBackend::executeInto` (admission) | `executeInFlight` (incremented) | — |
| `LocalBackend::admitLocal` / `finishLocal`, on the model's strand | `executeLatencyMs`, `executeErrors`, `executeInFlight` (decremented) | `beginSpan` once the call holds its instance's action gate, `endSpan` when it finishes |
| `SyncWorker::run()` | `queueDepth` (once, at drain) | — |
| `ReconnectCoordinator::onOnline()` | `reconnectAttempts` (per attempt), `reconnectOutcome` (once, tagged `outcome`) | — |
| `InMemoryOfflineQueue::enqueue`, `FileOfflineQueue::enqueue`, `SqliteOfflineQueue::enqueue` | `queueOverflow` (once per rejected call, at the queue's configured `maxDepth()`) | — |
| `RemoteServer::post` | `eventOversize` (once per dropped envelope, on the calling thread) | — |
| `RemoteServer::dispatchEnvelope` (shutdown check), `dispatchExecute`, on the server strand | `executeRefused` (once per refused execute, tagged `reason`) | — |
| `LocalBackend::executeInto`, unknown model id | `executeRefused` (`reason` `modelNotFound`) | — |
| `RemoteServer::startRemote`, `startTaskRemote`, `LocalBackend::admitLocal`, on the model's strand | `executeWaitMs` | — |
| `RemoteServer::fanOutEvents`, on the server strand: the fan-out of an execute's changes, a time fact's and an `announce`'s | `fanOutRecipients` (once per fan-out) | — |

`registerCount`/`deregisterCount` count every call, not just successful ones —
an unauthorized or malformed `register` still increments it, so the counter
reflects load on that path rather than only outcomes. `executeLatencyMs`/
`executeErrors` are scoped to the strand-posted dispatch itself; an `execute`
that fails before dispatch even starts (unknown model id, failed
authorization, `LimitPolicy` rejecting with `"server busy"`) does not touch the
latency/error metrics or the trace hooks, mirroring the fact that no strand
task ever ran; it is counted by `executeRefused` instead (see
[Refusals](#refusals)). On `RemoteServer`, a
`LimitPolicy::executeTimeout` firing before the strand task finishes still
lets that task run to completion later (the model action itself is never
interrupted, per `backend.md`'s `LimitPolicy` docs); when it does, its
`executeLatencyMs`/`executeErrors`/trace-span instrumentation still fires,
even though the client may have already received the timeout reply — the
in-flight gauge's paired decrement, by contrast, is centralized so it fires
exactly once regardless of which path (timeout or dispatch) resolves the call
first.

Both backends record a dispatch through one `detail::RunInstruments`, so the
two agree on every rule below.

The clock is read for `executeLatencyMs` only when a metric sink is installed
at the moment the call starts, once it holds its instance's action gate. A
call that starts with no sink emits no latency sample, even if a sink is
installed before it finishes: the start reading it would need was never taken.
With no sink installed, a dispatch costs no clock read. Tracing is decided
separately, at `beginSpan`.

`executeWaitMs` needs a reading at admission as well, taken only when a metric
sink is installed then (`dispatchExecute` after the in-flight slot is reserved,
`LocalBackend::executeInto`). A call emits a wait sample only when a sink is
installed at both readings. The wait covers the post to the model's strand and
the time spent queued behind the instance's earlier actions at its action
gate; it ends before `beginSpan`.

## Compile-time switch

CMake option `MORPH_ENABLE_OBSERVABILITY` (default `ON`). With it `OFF` the
`morph` target defines `MORPH_OBSERVABILITY_DISABLED` publicly: the headers are
mostly inline, so every translation unit that includes them, the library's own
and each consumer's, must see the same value, and a public definition on the
target gives them one. A consumer that does not use the CMake target keeps the
default (observability on) unless it defines the macro itself.

With the macro defined:

- `detail::emitMetric`, `detail::beginSpan` and `detail::endSpan` are empty
  inline functions, and `metricsEnabled()` is the constant `false`. The process-wide
  state (`detail::ObserveState`, `detail::observeState()`) does not exist.
- `LocalBackend` takes no clock reading in `executeInto`/`admitLocal`/`finishLocal` and keeps
  no in-flight counter or its two atomic updates per call: the counter exists
  only to feed `executeInFlight`.
- `setMetricSink`, `setTraceSink` and `ScopedObserveOverride` are templates
  (a defaulted template parameter for a complete type) whose body is a
  `static_assert` with the message `observability is compiled out
  (MORPH_ENABLE_OBSERVABILITY=OFF)`. Installing a sink in such a build is a
  compile error at the call site that names the option, rather than a sink that
  is never called. `= delete("...")` would carry the same text, but it is C++26
  and not every compiler the project builds with accepts it.
- `RemoteServer::health()` and `ServerConfig::healthHandler` are not part of
  the switch: readiness is not a metric.

Test cases that install a sink are wrapped in
`#if !defined(MORPH_OBSERVABILITY_DISABLED)`, as is the concepts example, so
the unit tests build and pass with the option `OFF` (the sink cases are absent
there). `tests/CMakeLists.txt` proves the refusal at configure time with
`try_compile`, on every platform: each of the three ways to install a sink must
fail to compile with the macro defined, with the message above in the compiler
output, and must compile without it.

## Thread safety

Metrics and tracing each have a `detail::SinkSlot` of their own, independent of
each other and of `morph::log`'s state — installing a metric sink never contends
with logging or tracing. `setMetricSink` and `setTraceSink` may be called from
any thread at any time, from inside a sink included.

**How an emit reaches the sink.** A slot holds the sink 16 times (`kShards`).
Each shard has its own mutex and its own reference-counted holder; all holders
share the one sink object. A thread is given a shard when it first emits, in
turn, and keeps it. An emit checks the slot's lock-free "enabled" flag, takes its
shard's lock, copies the counted reference, releases the lock and calls the sink.
Threads on different shards must not write a common cache line on this path, so
models whose strands run at once do not wait for each other's metrics. With more
than 16 emitting threads some of them share a shard.

**Installing** allocates all 16 holders, then swaps them in shard by shard, one
installer at a time. If an allocation throws, the old sink must stay in place
everywhere. Once the call has returned, every emit that starts afterwards must
reach the new sink; an emit that runs during the call reaches the old one or the
new one. A span may therefore begin in one sink and end in another, or in none.

**When a replaced sink is destroyed.** As soon as the call that replaced it has
swapped it out of every shard *and* the last emit that is inside it has returned,
whichever is later. The thread that does the later of the two destroys it:

- no emit is inside: `setMetricSink` / `setTraceSink` destroys it before it returns;
- an emit is inside: that emit's thread destroys it after the sink has returned.
  The setter does not wait, so a sink may replace itself.

It is never destroyed while a thread is inside it, never with a lock of the slot
held (so its destructor may emit or install), and it is not kept for a thread that
emitted once and is idle now. A host that toggles its sink therefore holds one at
a time. The last sink lives until the process-wide state is destroyed at exit.

**A sink is never invoked while a mutex is held, and never allowed to throw.**
The call happens inside a `catch (...)`. Both properties are load-bearing, because
a sink is host code called from the framework's hot paths:

- **Outside the lock.** `std::mutex` is not recursive, so a sink that emits a
  metric of its own — or reinstalls itself via `setMetricSink` — would deadlock
  against the very mutex its caller holds.
- **Inside `catch (...)`.** A throwing sink must not escape into the framework.
  `LocalBackend` brackets each dispatch with `beginSpan` / `emitMetric`
  / `endSpan` and settles the caller's `Completion` *after* them (`finishLocal`), precisely so a
  completion callback cannot observe the dispatch as finished before its metrics
  land. An exception escaping instrumentation would therefore skip
  `setValue`/`setException` entirely and be swallowed by the strand's
  catch-and-log (`LoggedTask`), leaving that `Completion` unsettled forever — a hung caller
  with neither a value nor an error, caused by a bug in a metrics callback.

A sink that throws is otherwise ignored (a failed `beginSpan` degrades to the
`0` sentinel every call site already handles): observability may not change
program behavior, and reporting the failure through `morph::log` would invite
the same re-entrancy this tolerates.
`RemoteServer`'s in-flight count (the one `LimitPolicy::maxInFlightExecutes`
gates, see [backend.md](backend.md)) is server-strand state: incremented at
admission and decremented by a task each reply posts back, so every
`executeInFlight` sample is emitted on the server strand and none is torn or
out of order with another. This seam
reuses that counter for the `executeInFlight` metric and `HealthStatus::inFlight`
rather than introducing a second, separately-maintained counter for the same
concept. `LocalBackend`'s in-flight counter is a
`std::shared_ptr<std::atomic<std::size_t>>` rather than a plain member: its
strand-posted tasks capture a copy of the `shared_ptr`, never `this`, so the
counter stays valid even if the backend is destroyed while a task is still
queued or running (see [backend.md](backend.md)'s Lifetime & ownership).

### What reaching a sink costs

The emits of one successful local call (a span and three metrics) to sinks that
do nothing, in nanoseconds of the emitting thread, and strand tasks per second
around the same emits and 1 us of work. Median of 7 runs, clang 19 `-O2`, WSL2 on a
32-thread x86-64 desktop that was also running other builds. "One mutex" is a
single lock and a single reference count for the whole process.

| Threads | Emits: one mutex | Emits: 16 shards | Tasks/s without sinks | with sinks: one mutex | with sinks: 16 shards |
|---:|---:|---:|---:|---:|---:|
| 1 | 124 ns | 122 ns | 0.89 M | 0.81 M | 0.81 M |
| 2 | 814 ns | 130 ns | 1.65 M | 1.29 M | 1.56 M |
| 4 | 1732 ns | 135 ns | 2.4 M | 1.39 M | 2.2 M |
| 8 | 4522 ns | 159 ns | (limited by the strands' own lock) | | |

With one call in flight a call's emits take the same time as with one mutex,
an uncontended lock and reference count five times. Counted by Callgrind, they
are 588 instructions against 555, from the shard lookup; with no sink installed
an emit is still one relaxed load.

## API reference

### `Metric`

`enum class Metric : std::uint8_t` — see [Metrics](#metrics) for the thirteen enumerators.

### `RefusalReason` / `refusalReasonName`

| Symbol | Signature | Notes |
|---|---|---|
| `RefusalReason` | `enum class RefusalReason : std::uint8_t` | The closed set of `executeRefused` reasons; see [Refusals](#refusals). |
| `refusalReasonName` | `[[nodiscard]] constexpr std::string_view refusalReasonName(RefusalReason) noexcept` | The `reason` tag value: the enumerator's name. Present when observability is compiled out. |

### `MetricEvent`

| Member | Type | Notes |
|---|---|---|
| `metric` | `Metric` | Which metric this observation is for. |
| `value` | `double` | The observed value. |
| `tags` | `std::span<const std::pair<std::string_view, std::string_view>>` | Dimensions; empty for untagged metrics. |

### Metric configuration

| Symbol | Signature | Notes |
|---|---|---|
| `MetricSink` | `using MetricSink = std::function<void(const MetricEvent&)>` | Sink type. |
| `setMetricSink` | `void setMetricSink(MetricSink)` | Thread-safe. `nullptr` disables metrics. See [Thread safety](#thread-safety) for when the replaced sink is destroyed. Refused at compile time when observability is compiled out. |
| `metricsEnabled` | `[[nodiscard]] bool metricsEnabled() noexcept` | Lock-free hot-path check (relaxed atomic load). `constexpr false` when observability is compiled out. |

### `SpanId` / `TraceSink`

| Symbol | Signature | Notes |
|---|---|---|
| `SpanId` | `using SpanId = std::uint64_t` | `0` is the "no span" sentinel. |
| `TraceSink::beginSpan` | `std::function<SpanId(std::string_view requestId, std::string_view modelType, std::string_view actionType)>` | Called at dispatch start (on the strand). |
| `TraceSink::endSpan` | `std::function<void(SpanId, bool ok)>` | Called at dispatch end. |
| `setTraceSink` | `void setTraceSink(TraceSink)` | Both callbacks must be set to enable tracing. Thread-safe. Refused at compile time when observability is compiled out. |

### `ScopedObserveOverride`

RAII guard, snapshot-only constructor, restores the previous metric and trace
sinks on destruction. Mirrors `morph::log::ScopedLoggerOverride`'s
snapshot-only constructor; used by tests to avoid leaking a sink across test
cases. Not copyable or movable. Refused at compile time when observability is
compiled out.

### `RemoteServer::HealthStatus` / `health()` / `ServerConfig::healthHandler`

See [backend.md](backend.md)'s `RemoteServer` API reference table.

### Internal detail (not for direct use)

| Symbol | Signature | Notes |
|---|---|---|
| `detail::ObserveState` | struct | Process-wide singleton: a `SinkSlot` for metrics and one for tracing. |
| `detail::SinkSlot<Sink>` | class template | One replaceable sink in 16 shards: `install(shared_ptr)`, `acquire()` (a counted reference, or null with no sink), `enabled()`. |
| `detail::observeState` | `ObserveState& observeState()` | Meyers singleton accessor. |
| `detail::emitMetric` | `void emitMetric(Metric, double, std::span<const std::pair<std::string_view, std::string_view>> tags = {})` | Framework-internal emit entry point; no-op (one atomic load) if no sink installed. |
| `detail::beginSpan` | `[[nodiscard]] SpanId beginSpan(std::string_view, std::string_view, std::string_view)` | Framework-internal; returns `0` if tracing disabled. |
| `detail::endSpan` | `void endSpan(SpanId, bool)` | Framework-internal; no-op if `id == 0` or tracing disabled. |
| `detail::emitRefusal` | `void emitRefusal(RefusalReason)` | Framework-internal; emits `executeRefused` tagged `reason`. One relaxed load with no sink installed. |
| `offline::detail::reconnectOutcomeName` (`offline/reconnect_coordinator.hpp`) | `constexpr std::string_view reconnectOutcomeName(ReconnectOutcome) noexcept` | Maps a `ReconnectOutcome` to the `reconnectOutcome` metric's `"outcome"` tag value. |

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| API surface | Mirrors `morph::log` exactly: public config functions + internal `detail::` emit helpers | Consistency with the framework's one existing observability seam; engineers who know `morph::log` already know this API's shape. |
| Two independent sinks (metric, trace), each with its own slot | No shared state between them | Installing/using one never contends with the other; matches the fact that they observe different things (numbers vs. spans) and can be wired to entirely different backends. |
| Sink held once per shard | 16 locks and 16 reference counts for one sink, a thread keeps to one | An emit must write somewhere to keep the sink alive during the call. A single lock and count are two cache lines that every strand writes. Reading the sink through a bare atomic pointer writes nothing, but then a replaced sink can never be freed safely; hazard pointers or epochs would free it at an unknown later time, with the host's captures in it. |
| `registerCount`/`deregisterCount` count every call, not just successes | Counts attempts | Gives an accurate load/rate signal on that path (an unauthorized or malformed register still costs the server work); `executeErrors` is the separate counter for outcome-scoped failure signal on the execute path. |
| `RemoteServer`'s in-flight metric reuses the in-flight count | No second counter added | `LimitPolicy::maxInFlightExecutes` already needs an in-flight count with exactly this admit/complete lifecycle; a parallel one for the metric alone would have to be kept in lockstep for no benefit. `health()`'s `inFlight` field reads the same count. |
| `LocalBackend`'s in-flight counter lives in the shared run state, held by `shared_ptr`, not a plain atomic member | Avoids capturing `this` in a strand-posted lambda, and one `shared_ptr` copy per run covers it and the cancel record | `LocalBackend`'s existing strand tasks already avoid `this` captures for lifetime safety (see Limitations); the counter follows the same rule rather than becoming a new dangling-pointer risk. `RemoteServer`'s equivalent count is a plain member of its server-strand state, reached through tasks that capture `self = shared_from_this()`, keeping the whole object alive. |
| `ServerConfig::healthHandler` is called from the constructor | Once, synchronously, with the initial status | A subscriber gets a baseline status without waiting for the first transition; nothing else can reach the server yet, so the call needs no strand. |
| `ready`'s sole mutator is `beginShutdown()` | `RemoteServer` sets `_ready` to `false` only from `beginShutdown()`, never back to `true` | Readiness has exactly one transition a load balancer needs to see — "stop sending me new work" — and shutdown is the one event that causes it ([backend.md](backend.md#graceful-shutdown-beginshutdown--drainedwithin)). A server with no un-shutdown has no second transition to report. |

## Limitations

- **No sampling/aggregation/histograms in `morph`.** The framework emits raw
  observations (a value or a count of `1`); rate-limiting, histogram bucketing,
  and sampling are the host sink's job, exactly as `morph::log` ships no log
  rotation or filtering beyond level.
- **No metrics/tracing/HTTP dependency shipped.** The seam is a
  `std::function` pair the host wires to Prometheus, StatsD, OpenTelemetry, or
  a test spy; there is no bundled backend.
- **`ready` reports shutdown only.** It is `true` until `beginShutdown()` and
  `false` after, and reflects nothing else — not backend load, not a failing
  dependency. See [Health / readiness](#health--readiness).
- **No preemption or control.** Metrics/health *observe*; they never throttle
  or cancel work. Bounding behavior belongs to [backend.md](backend.md)'s
  `LimitPolicy`, which this seam only makes visible.
- **Does not change dispatch semantics or the wire.** The hooks wrap existing
  call sites; there are no new envelope fields and no behavior change when
  unconfigured.
- **`executeLatencyMs`/`executeErrors`/`executeWaitMs` (and, on `LocalBackend`,
  `executeInFlight`) are scoped to the strand-posted dispatch.** A fast-fail
  before the strand task is posted (unknown model id, failed authorization, a
  `LimitPolicy` rejection) emits none of them; it emits `executeRefused` — see
  [Refusals](#refusals).
- **`fanOutRecipients` counts addressed connections, not delivered events.** A
  connection held back behind its backlog, or with no writer, is counted;
  its outbox decides what it is sent. A connection whose re-authorisation
  dropped every topic it was due gets only a `resync` and is not counted.

## Cross-references

- [logger.md](logger.md) — the replaceable-sink pattern (global `std::function`
  sink, mutex-guarded swap, lock-free hot-path check) this seam copies, and the
  sink-signature limitation (`(LogLevel, string_view)` carries no structured
  numbers or spans) that makes a separate seam necessary.
- [backend.md](backend.md) — `RemoteServer`/`LocalBackend` dispatch call sites
  the metric/trace hooks wrap, the in-flight count this seam reuses, and where
  `HealthStatus`/`health()`/`ServerConfig::healthHandler` live.
- [offline.md](../offline/offline.md) — `SyncWorker`/`ReconnectCoordinator` and
  the `IOfflineQueue` depth the `queueDepth`/`reconnectAttempts`/
  `reconnectOutcome` metrics report on.
- [session.md](../session/session.md) — `Context::requestId`, reused as the
  trace correlation id.
- [profiler.md](profiler.md) — compile-time Tracy instrumentation behind
  `MORPH_ENABLE_TRACY`. A build option rather than a sink: it is not wired
  through this seam, and it links the phases of one call by the same
  `requestId`.
