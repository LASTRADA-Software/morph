# `morph::offline` — offline support

`morph::offline` provides the building blocks for a network-aware application
that degrades gracefully when the backend is unreachable. It covers four
concerns:

1. **Detecting** the connectivity state (`NetworkMonitor`).
2. **Queuing** actions that could not be delivered (`IOfflineQueue`,
   `InMemoryOfflineQueue`, `FileOfflineQueue`, `SqliteOfflineQueue`).
3. **Replaying** queued actions on reconnect, with retry and dead-letter
   semantics (`SyncWorker`).
4. **Orchestrating** the reconnect → activate → bind → replay sequence
   (`ReconnectCoordinator`, `ReconnectOutcome`, `ReconnectCoordinatorConfig`).

All types live in `morph::offline`.

## Type overview

| Type | Header | Role |
|---|---|---|
| `NetworkMonitor` / `NetworkMonitorConfig` | `network_monitor.hpp` | Periodic probe on the I/O loop + online/offline state machine. |
| `QueueItem`, `IOfflineQueue`, `InMemoryOfflineQueue` | `offline_queue.hpp` | Passive store of undelivered actions (opaque payloads); durable retry-attempt tracking. |
| `FileOfflineQueue` | `file_offline_queue.hpp` | Reference NDJSON-file-backed durable queue; no extra dependency, ships by default. |
| `SqliteOfflineQueue` | `sqlite_offline_queue.hpp` | Reference SQLite-backed durable queue; opt-in (`MORPH_BUILD_OFFLINE_SQLITE`). |
| `SyncWorker` / `SyncResult` / `SyncWorker::DeadLetterSink` | `sync_worker.hpp` | Drains + replays a queue with durable-attempt-aware retry/dead-letter. |
| `ReconnectCoordinator`, `ReconnectOutcome`, `ReconnectCoordinatorConfig`, `ReconnectCoordinator::Deps` | `reconnect_coordinator.hpp` | Orders reconnect → activate → bind → replay, with abort checks. |

## Contents

- [NetworkMonitor](#networkmonitor)
- [NetworkMonitor callback constraint](#networkmonitor-callback-constraint)
- [Offline queue](#offline-queue)
  - [`IReplayLedger`: the replay-consumer half](#ireplayledger-the-replay-consumer-half)
  - [`applyOnce`: a write guarded by the ledger](#applyonce-a-write-guarded-by-the-ledger)
  - [One owner](#one-owner)
- [Ownership: who enqueues](#ownership-who-enqueues)
- [SyncWorker](#syncworker)
- [Consistency model](#consistency-model)
- [Conflict resolution on replay](#conflict-resolution-on-replay)
- [ReconnectCoordinator](#reconnectcoordinator)
- [End-to-end integration](#end-to-end-integration)
- [Failure modes](#failure-modes)
- [Limitations](#limitations)
- [Design decisions](#design-decisions)
- [Lifetime annotations](#lifetime-annotations)
- [Cross-references](#cross-references)

## NetworkMonitor

A loop timer on an `exec::IoLoop` calls a user-supplied probe function at
regular intervals. The monitor starts *online* and transitions to *offline*
only after `failureThreshold` consecutive failures. It returns to *online*
after `onlineThreshold` consecutive successes. The probe and the callbacks run
on the loop's thread — the application's one I/O loop, shared with its
sockets and timers, when it passes one in; a private one otherwise.

The monitor is non-copyable and non-movable. Destroy it to stop monitoring.

Cross-thread surface: `isOnline()` (an atomic read), and `stop()` and the
destructor (which run on the loop and wait for it). Everything else — the
counters, the timer, the callbacks — is touched only on the loop.

### `NetworkMonitorConfig`

| Field | Type | Default | Purpose |
|---|---|---|---|
| `probeInterval` | `std::chrono::milliseconds` | `5s` | Time between probe calls. |
| `failureThreshold` | `int` | `3` | Consecutive failures before going offline. |
| `onlineThreshold` | `int` | `1` | Consecutive successes before going online. |

Declared outside `NetworkMonitor` so its default member initialisers are fully
parsed before any constructor default argument evaluates — a nested incomplete
type breaks constructor-default-argument lookup on clang/GCC.

### `NetworkMonitor` API

| Member | Signature | Notes |
|---|---|---|
| `ProbeFunction` | `std::function<bool()>` | Returns `true` when the network is reachable. |
| `Callback` | `std::function<void()>` | Called on state change. |
| `Config` | `NetworkMonitorConfig` | Alias for the config struct. |
| ctor | `NetworkMonitor(IoLoop& loop, ProbeFunction, Callback onOffline, Callback onOnline, Config = {})` | Posts the first probe timer to `loop`, which must outlive the monitor. |
| ctor | `NetworkMonitor(ProbeFunction, Callback onOffline, Callback onOnline, Config = {})` | The same on a private `IoLoop` the monitor owns (natively, one thread). |
| dtor | `~NetworkMonitor()` | Calls `stop()`. Safe from anywhere, including the monitor's own probe or callback. |
| `isOnline()` | `bool isOnline() const noexcept` | Reads an atomic flag; safe from any thread. |
| `stop()` | `void stop()` | Retires the probe timer, on the loop: posted and waited for from another thread, so no probe or callback is running once it returns; inline from the probe or a callback, which then finish normally. Idempotent. |

**Probe exceptions are swallowed** — a throwing probe is treated as a failed
probe (`safeProbe` catches everything and returns `false`).

**Callback exceptions are logged and swallowed** — a throwing `onOffline` or
`onOnline` is logged at `error` (`safeNotify`), the state change it reported
stands, and the timer is re-armed as usual. The callbacks run from the probe
timer before the re-arm, so an exception let through would stop probing for
good, and on a caller-driven loop it would also come out of the host's
`runOnce()`.

## NetworkMonitor callback constraint

**The probe, `onOffline` and `onOnline` run on the I/O loop's thread, inline
inside the probe timer's callback.** The timer fires, `safeProbe` runs, then
`handleProbeResult` invokes the callback *before* the timer is re-armed. There
is no executor, no second thread, and no queue between the probe result and
the callback — whatever the callback does, the loop does.

Consequences:

- **A blocking probe or callback stalls the whole loop.** While it runs no
  other probe, no socket read or write and no timer on the same `IoLoop`
  makes progress. A callback that blocks for 30s means 30s of connectivity
  blindness and 30s of stalled connections. A probe that needs a slow check
  (a TCP connect, an HTTP round trip) should start it elsewhere and report the
  last result it has.
- **The reconnect sequence must not run on the loop.** A reconnect can spin
  for up to `maxAttempts * retryDelay` (≈20s at defaults) of retry-and-sleep,
  and a replay executes arbitrarily long work. Running either *inside* a
  callback — calling the `Deps` steps or `bridge.switchBackend(...)` directly,
  or giving the coordinator the I/O loop as its executor — runs *seconds of
  retry loop on the I/O loop*, which is exactly the thread that is supposed to
  be watching the network and carrying the connection being retried.
- **The safe shape is: set an atomic, or post to an executor, and return.**
  The callback should do O(1) work — flip a flag, `post()` a lambda onto a
  worker executor — and let the heavy sequencing run elsewhere.
  `ReconnectCoordinator::onOnline()`/`onOffline()` and `SyncWorker::run()`
  have that shape themselves: each only posts to its owner and returns, so a
  callback may call them directly as long as that owner is a worker executor,
  not the I/O loop (see [End-to-end integration](#end-to-end-integration)).

Calling `stop()`, or destroying the monitor, from within the probe or a
callback is supported — the timer holds the monitor's loop-side state until the
callback returns — but it is still code running on the loop and must not block
first.

See [concurrency_and_lifetimes.md](../concurrency_and_lifetimes.md) for the framework-wide rule that
notification callbacks marshal work off the thread that raised them.

## Offline queue

### `QueueItem`

| Field | Type | Purpose |
|---|---|---|
| `id` | `uint64_t` | Stable identifier assigned at enqueue time. **Queue-local** — not a cross-subsystem key. |
| `payload` | `std::string` | Opaque serialised representation of the queued action. |
| `idempotencyKey` | `std::string` | Optional caller-supplied dedup token, stable across subsystems and restarts for one logical op. Empty by default. |
| `attempts` | `uint32_t` | Durable retry count, authoritative when the queue persists it via `setAttempts()`. Defaults to `0`. |

The payload format is the caller's choice — JSON, binary-hex, plain text, etc.

#### `idempotencyKey`: deduping against the journal

`QueueItem::id` is **queue-local** — both shipped durable queues re-present the
*stored* `id` after a restart, and the journal's `seq` is journal-local,
so the two subsystems share no identity. That is exactly the seam where an op can
be **double-applied**: the offline queue and the journal can each replay the same
logical operation with nothing to recognise it as already-applied.

`idempotencyKey` is the shared dedup token that closes it. It is a caller-minted
value — a stable content hash or a client-generated operation id (e.g. a UUID),
reused if the *same* op is re-enqueued — that stays constant for one logical
operation across the queue, the journal, and process restarts. A replay consumer
that has applied an op records its key and skips any later item (from either
path) carrying the same key.

Set it by enqueuing through the two-argument overload:

```cpp
queue.enqueue(serialise(action), operationId(action));  // payload + idempotency key
```

The queue **stores the key verbatim and never interprets it**. The key is opaque
to `morph::offline`, just like the payload.

Uniqueness enforcement is a **floor, not a prohibition**. The interface does not
*require* an implementation to enforce uniqueness, so a replay consumer must
always dedup on the key itself — a conforming queue may present the same key
twice. An implementation is nonetheless **permitted** to dedup at enqueue time as
a deliberate strengthening: `InMemoryOfflineQueue` never dedups, while
`FileOfflineQueue` (linear scan) and `SqliteOfflineQueue` (partial unique index)
both do.

Where an implementation does dedup, these are the semantics — identical in both,
and pinned for every shipped implementation by
`tests/offline_queue_conformance.hpp`:

- Only a **non-empty** key already carried by a **pending** item is a dedup
  candidate. An empty key is never a dedup token: two empty-key enqueues always
  produce two distinct items, in every implementation.
- The call **succeeds** and returns the **existing** item's id, so the return
  value does not distinguish a store from a hit.
- A hit is **first-write-wins with silent payload loss** — the new payload is
  discarded, the pending item keeps the payload it already had, and no error is
  raised and nothing is reported to the caller. A caller that re-enqueues a
  *corrected* payload under an unchanged key loses the correction; mint a new key
  when the payload changes.
- `markDone()` releases the key: once the pending item is gone, the same key
  enqueues normally again.
- A durable queue still recognises the key after a reopen.

**The dedup contract.** The offline queue replay and the journal replay must be
wired so a logical op is applied **at most once**. There are two ways to satisfy
it, and a host must pick one:

1. **Mutually exclusive replay** — drive replay through exactly one path (the
   `SyncWorker` queue path *or* the journal replay), never both over the same
   ops. This is the default guidance (see
   [Conflict resolution on replay](#conflict-resolution-on-replay) and the
   journal cross-reference) and needs no key.
2. **Shared idempotency key** — if both paths can replay the same ops, every
   enqueued item and its corresponding journal entry must carry the *same*
   `idempotencyKey`, and the replay consumer must dedup on it (apply a key once,
   skip repeats). The framework provides the *field*, and (below)
   `IReplayLedger` for the *mechanism*; wiring either into a specific
   replay/flush path is the host's responsibility (that logic lives in
   `sync_worker.hpp` and the app's journal-replay code, not in the queue).

### `IReplayLedger`: the replay-consumer half

The two paragraphs above define the *contract* — dedup on a shared key. The
mechanism is `morph::offline::IReplayLedger`
(`include/morph/offline/replay_ledger.hpp`), and it lives in the framework
because every host that dedups a retried write otherwise hand-writes the same
op-id-keyed table answering "has this already been applied?" (`bookmarks`'
import path is the ladder's consumer):

```cpp
enum class RecordOutcome : std::uint8_t { Recorded, AlreadyRecorded, NotKeyed };

struct IReplayLedger {
    std::optional<std::string> lookup(std::string_view scope, std::string_view opId) const;
    [[nodiscard]] RecordOutcome record(std::string_view scope, std::string_view opId, std::string payload);
    // For a caller off the ledger's owner: runs there, answers on replyExec.
    Completion<std::optional<std::string>> lookup(IExecutor& replyExec, std::string_view scope,
                                                  std::string_view opId) const;
    Completion<RecordOutcome> record(IExecutor& replyExec, std::string_view scope, std::string_view opId,
                                     std::string payload);
protected:
    virtual std::optional<std::string> doLookup(std::string_view scope, std::string_view opId) const = 0;
    virtual RecordOutcome doRecord(std::string_view scope, std::string_view opId, std::string payload) = 0;
    virtual Completion<std::optional<std::string>> askLookup(IExecutor&, std::string scope,
                                                             std::string opId) const;  // default: answers here
    virtual Completion<RecordOutcome> askRecord(IExecutor&, std::string scope, std::string opId,
                                                std::string payload);  // default: records here
};
```

The public verbs are non-virtual and refuse an empty `opId` before reaching the
protected hooks, so an implementation cannot get that rule wrong.
`InMemoryReplayLedger(IExecutor& owner)` is the framework's own implementation,
owned like the queues ([One owner](#one-owner)): its synchronous `lookup()` and
`record()` run only on the owner, and a caller elsewhere uses the `replyExec`
forms.

**Rules every implementation must keep.** Each is checked by
`tests/replay_ledger_conformance.hpp`, which runs against
`InMemoryReplayLedger` (`tests/test_replay_ledger.cpp`) and against a SQL
ledger, billing's `ConsumedEvents` in `examples/lims`
(`examples/lims/tests/test_replay_ledgers.cpp`), so a rule an in-memory map
keeps for free is also checked where a unique index decides it.

- `record()` of an id not yet recorded must store the payload and return
  `RecordOutcome::Recorded`; `lookup()` then returns that payload.
- `record()` of an id already recorded within the same scope must keep the
  existing payload, must not throw, and must return
  `RecordOutcome::AlreadyRecorded` (first-write-wins). A SQL implementation
  therefore inserts in a form that skips a row repeating its unique key
  (`INSERT ... ON CONFLICT DO NOTHING`) and reads the outcome from the rows it
  changed; an insert that fails on the key would also abort the caller's
  transaction on some servers, before the caller could react.
- `record()` with an empty `opId` must store nothing and return
  `RecordOutcome::NotKeyed`; `lookup()` with an empty `opId` always returns
  `std::nullopt`.
- The same `opId` under two scopes is two entries; the empty scope is an
  ordinary scope.
- An empty payload is a hit, not a miss.

`RecordOutcome` is a closed set: a caller dispatches on it with a `switch`
naming all three values, and no implementation returns anything else.

**Key scope.** An entry is unique within `(scope, opId)` of one ledger. Two
ledger instances share nothing unless they are views of one table, as every
`ConsumedEvents` constructed over the same database is.

**Lifetime.** An entry lives as long as the store behind the ledger: the
process for `InMemoryReplayLedger`, the table for a SQL ledger. No verb removes
one.

### `applyOnce`: a write guarded by the ledger

`morph::offline::applyOnce(lookup, begin, write)`
(`include/morph/offline/apply_once.hpp`) is the sequence every consumer of a
ledger runs, in one place:

1. `lookup()`. An engaged answer is returned and nothing else runs.
2. `begin()` opens the host's transaction; `write(transaction)` makes the write
   and records its id inside it, returning a `GuardedWrite<Result>` that
   carries the guard's `RecordOutcome` and the write's result.
3. `Recorded` or `NotKeyed`: the transaction is committed and the result
   returned. An unkeyed write has no identity to deduplicate on, so it is
   applied every time.
4. `AlreadyRecorded`: another call recorded the id after step 1. The
   transaction is destroyed uncommitted — the host's write is rolled back —
   and `lookup()` runs again; the winner's result is returned.

The transaction is the host's type: `commit()` commits, and destruction
without `commit()` rolls back (`GuardTransaction`). The framework has no SQL
dependency, so it cannot open the transaction itself; it owns only the
decision of when to commit and when to roll back, which is the part each
consumer would otherwise get wrong on its own.

`lookup()` is the host's too, not necessarily an `IReplayLedger::lookup()`. A
consumer whose dedup record is its own row — inventory's consumed-event row,
with a unique event id — passes the read of that row, inserts the row as the
write's first statement in the same skipping form, and reports the outcome of
that insert as the guard's. The first lookup runs before the transaction is
opened, the second after it is rolled back, so neither holds a read lock across
the write.

**Failure.** A throw from `begin()`, `write()` or `commit()` propagates
unchanged; once the transaction exists, the throw destroys it uncommitted, so
nothing the call wrote is kept and the id stays free for the next delivery. A
throw from either `lookup()` propagates unchanged. When the guard reports
`AlreadyRecorded` and the second lookup finds nothing, or a write that won
returns no result, the host's lookup and guard disagree and there is no answer
to give: `applyOnce` throws `GuardedWriteError`, after the rollback.

**State and operation.** The outcome is the one field that changes what
`applyOnce` does, and `tests/test_replay_ledger.cpp` crosses each value with
the step it decides: an id already recorded (no write), a race lost between
lookup and write (rollback, winner answered, one row kept), a host write that
throws inside the transaction (rollback, id still free), an unkeyed write
(applied twice). `examples/lims` runs the same race against SQLite for its two
event consumers and its ledger's postings.

`lookup()` engaged means "already decided"; the string is whatever `record()`
stored, empty for a skip-only caller that only cares about the hit. Both an
empty `scope` (the bare-key shape) and an empty `payload` (skip-only) are
valid, ordinary values, not special cases — only an empty `opId` is refused:
it is never reported as decided, in every conforming implementation, because
an empty id is not an identity.

**Why `include/morph` supplies the interface but never the table.**
The framework has no SQL dependency (it uses no Lightweight API) to open a
connection with. A host's ledger stores its row in the *same database and the
same transaction* as the write it guards, so the check-then-set commits
atomically with the operation's effect; a morph-owned store opening its own
connection would break exactly that atomicity — the defect a hand-written
ledger on a separate connection has. So the table, the connection, and the transaction stay
app-side, per rung — a concrete `IReplayLedger` is constructed over the
model's *already-open* mapper/transaction (see `BookmarksReplayLedger` in
`examples/bookmarks/src/models/bookmark_model.cpp` for the reference shape —
a file-local class, not its own header: it has exactly one consumer, and a
header with no translation unit of its own has no `compile_commands.json`
entry, which is what clang-tidy needs to see it at all) — and only the
contract, plus
`tests/replay_ledger_conformance.hpp` to check an implementation against it,
is promoted.

**No base class for consumers.** A model holds or is handed an
`IReplayLedger&`; it never derives from one — a host's dedup table is
typically a free function or a plain member, and a base-class design would be
un-adoptable by those.

**One mechanism, two response families.** The two shapes a host's dedup takes —
response-replay (a retried transfer that must return the original stored
result on a hit) and skip-only (bookmarks's import path, which returns only
"already applied, nothing to replay") — are not a fork in the interface. They are the same
`lookup()` read by two different callers: what a hit *means* is the model's
decision, not the ledger's. A repeated `record()` is
a no-op on the stored entry, as `morph::journal::IActionLog`'s idempotency-key
dedup is (opaque key, non-empty keys only); the ledger also reports it, because
its caller has a write of its own to roll back.

**`InMemoryReplayLedger` materialises its key on every lookup, on purpose.**
Its `doLookup` builds two `std::string`s from its `string_view` parameters only
to probe a `std::map<std::pair<std::string, std::string>, std::string>`. A
transparent comparator would remove both. It is left in place because the class
has no shipping caller: `InMemoryReplayLedger` is constructed only by tests, and
the one production `IReplayLedger::lookup()` call site
(`examples/bookmarks/src/models/bookmark_model.cpp`, once per
`ImportBookmarks`) runs against `BookmarksReplayLedger`, whose `doLookup` is a
SQL round-trip. Measured with clang 22 `-O2`, counting `operator new`, 2e6
iterations: 2.00 allocations per lookup with both key halves past libstdc++'s
15-character SSO buffer, 1.00 with one past it, 0.00 with both inside — costing
3.4 ns of a 31.6 ns lookup. It is parked on that census rather than on the size of
the number, and becomes worth doing the moment a per-request caller of this
class exists; the header's own `doLookup` comment carries the full table and
the shape of the fix.

### `IOfflineQueue`

Minimal interface for durable storage of undelivered actions. Accepts items
while offline; `SyncWorker` drains and replays them on reconnect.

| Member | Signature | Notes |
|---|---|---|
| `enqueue` | `uint64_t enqueue(std::string payload)` | Appends payload with no idempotency key. Returns a stable (queue-local) id. |
| `enqueue` | `uint64_t enqueue(std::string payload, std::string idempotencyKey)` | Appends payload carrying the dedup key (stored on `QueueItem::idempotencyKey`). Virtual with a default that delegates to the one-arg `enqueue` then stamps the key via the protected `setIdempotencyKey`, so an implementation need override only the one-arg form; the key is dropped by an implementation with no per-item storage that overrides neither. |
| `drain` | `std::vector<QueueItem> drain()` | Returns all pending items in enqueue order, without removing them. Safe to call multiple times — items survive between `drain()` and the corresponding `markDone()`. |
| `markDone` | `void markDone(uint64_t itemId)` | Removes the item identified by `itemId`. No-op if not found. |
| `setAttempts` | `void setAttempts(uint64_t itemId, Attempts attempts)` | Persists an updated attempt count for an item. **Public** (unlike `setIdempotencyKey`) because `SyncWorker` calls it from outside the queue after every failed replay. Default no-op; `InMemoryOfflineQueue` overrides it to update the in-deque item. A queue that overrides it to store the count durably makes `SyncWorker`'s retry budget survive a process restart. The count is an `Attempts`, not a bare `uint32_t` — see "`Attempts`: why the count has its own type" below. |
| `size` | `std::size_t size() const` | Number of pending items, without removing them. Default calls `drain().size()` — correct but O(n) and allocates a full snapshot to answer a size query; every shipped implementation overrides it with a direct count. |
| `maxDepth` | `std::optional<std::size_t> maxDepth() const` | The capacity `enqueue()` enforces, or `std::nullopt` if unbounded. Default: `std::nullopt`, so an implementation that does not override it is unbounded. |
| `setIdempotencyKey` (protected) | `void setIdempotencyKey(uint64_t itemId, std::string key)` | Hook the default two-arg `enqueue` uses to stamp the key onto an already-enqueued item. Default no-op. Every shipped queue stores a key per item and so overrides it: a queue that stores keys **must** store the key the default `enqueue` stamps (conformance: "the base default stamps a key nothing else holds"). `InMemoryOfflineQueue`, which never deduplicates, stamps whatever it is given. **A conflicting non-empty key is skipped, never raised** — an implementation that deduplicates leaves the item unkeyed rather than failing, because the default `enqueue` has already inserted by the time it stamps, so the row exists either way and an exception could not undo it. That path therefore yields an extra *unkeyed* item, not a dedup hit; a caller wanting dedup uses the virtual two-arg `enqueue` (see below). |

`drain()` is `const` — it takes a snapshot and mutates nothing, so `size()`'s
default can call it (and so can an application) without needing a non-`const`
reference to the queue.

Three completion overloads serve a caller that is not on the queue's owner
(see [One owner](#one-owner)):

| Member | Signature | Notes |
|---|---|---|
| `enqueue` | `Completion<uint64_t> enqueue(IExecutor& replyExec, std::string payload, std::string idempotencyKey = {})` | Enqueues on the owner; the id is delivered on `replyExec`. A full queue rejects it with `OfflineQueueFullError`. |
| `drain` | `Completion<std::vector<QueueItem>> drain(IExecutor& replyExec) const` | Snapshots on the owner; delivered on `replyExec`. |
| `size` | `Completion<std::size_t> size(IExecutor& replyExec) const` | Counts on the owner; delivered on `replyExec`. |

They are non-virtual, each over a protected virtual hook (`askEnqueue`,
`askDrain`, `askSize`) whose default answers synchronously where it is asked —
right for an implementation with no owner, such as a queue a
host writes over its own database. A virtual overload would be hidden by every
implementation that overrides only the synchronous verb, which
`-Woverloaded-virtual` rejects.

### One owner

Every queue morph ships — `InMemoryOfflineQueue`, `FileOfflineQueue`,
`SqliteOfflineQueue` — takes its **owner** executor as the first constructor
argument and touches its items, its file or its SQLite connection only there.
The owner must run one task at a time.

| Verb | On the owner | Elsewhere |
|---|---|---|
| `markDone`, `setAttempts`, `setIdempotencyKey` | Run at once | Posted to the owner; return at once. A failure there is logged and the item stays queued |
| `enqueue`, `drain`, `size` | Run at once | Not allowed: reported by the owner check (a debug assertion, or a test's probe) |
| `enqueue(replyExec, …)`, `drain(replyExec)`, `size(replyExec)` | Run at once; answer delivered on `replyExec` | Posted to the owner; answer delivered on `replyExec` |
| `maxDepth` (and `SqliteOfflineQueue::synchronousLevel`/`journalMode`) | Anywhere: fixed at construction | Anywhere |

"On the owner" is `exec::detail::OwnerAffinity`'s answer: inside a task of the
owner, or on the constructing thread when it was outside every executor's
task — the GUI thread that built the queue.

`enqueue` stays synchronous on the owner because it answers with the item's id
and throws `OfflineQueueFullError`, which a posted call could not return.

The three queues route every verb in this table through one base,
`OwnedOfflineQueue<Queue, Name>` (`offline_queue.hpp`), so the table holds for
all of them by construction. The queue keeps only its `State` and its
constructor: the base forwards each verb to the `State` member of the same
name, and names the access `"<Name>::<verb>"` (`"FileOfflineQueue::markDone"`),
the site the owner check and a failed posted write report. The single-argument
`enqueue` is the two-argument one with an empty key. The queue's `State`
enforces `maxDepth`; the base keeps a copy for `maxDepth()`, which is read
anywhere.

**The queue's owner is its `SyncWorker`'s.** The drain calls `drain()`,
`markDone()` and `setAttempts()` synchronously, so the queue belongs to the
worker's owner or to the executor that strand runs over: a client gives its
`SqliteOfflineQueue` the GUI executor, and its worker the coordinator's strand
over that same executor. The application's
`enqueue` on the GUI thread and the worker's drain are then tasks of one
thread, and the queue needs no lock.

**Durability is per mutation, on the owner.** Each `FileOfflineQueue`
mutation appends its line and fsyncs before returning on the owner, and each
`SqliteOfflineQueue` write is its own committed statement; the owner runs them
one at a time. The constructors — the file replay and compaction, the SQLite
schema and pragmas, the containing directory's fsync — run on the constructing
thread before the queue is shared.

**Teardown.** A queue keeps its state in a `std::shared_ptr` every posted task
holds, so it can be destroyed on any thread; a `markDone` posted before then
still runs on the owner, and the file or connection closes with the last task
that holds it. The owner must outlive the queue and run what it posted.

### `Attempts`: why the count has its own type

With two adjacent, mutually convertible unsigned integers —
`setAttempts(uint64_t itemId, uint32_t attempts)` —
`bugprone-easily-swappable-parameters` fires at every implementation, so every
implementor, in this tree and out of it, would hand-write a suppression for a
hazard they did not choose. That is the framework exporting its lint bill to
its consumers, and the suppression leaves the hazard in place.

The hazard is not theoretical, and it is **silent in both directions**:
`setAttempts()` on an unknown id is a documented no-op
(`tests/test_offline_queue.cpp`, `tests/test_file_offline_queue.cpp`), so a
transposed call writes an attempt count into an id nothing matches, returns
normally, and throws nothing. The real item's count never advances. The defect
surfaces much later, as a `SyncWorker` retry budget that never exhausts and a
poison payload that replays forever.

`morph::offline::Attempts` removes it rather than suppressing the warning
about it:

- **Implicit from a narrow integer**, so `setAttempts(id, 3)` and
  `setAttempts(id, counter)` read naturally at the call site.
- **Not constructible from a 64-bit integer**, which is what a `QueueItem::id`
  is. `setAttempts(attempts, itemId)` therefore does not compile.
- A genuinely 64-bit count is still expressible, with the narrowing visible at
  the call site: `setAttempts(id, static_cast<std::uint32_t>(count))`.

`QueueItem::attempts` stays a plain `uint32_t`: it is a struct field, reached
by name, with no adjacent same-typed field to transpose it with. The hazard is
in the *parameter list*, and that is where the type is.

Two `static_assert`s below `IOfflineQueue` hold the property in place, and they
are written as a pair on purpose: one asserts the transposed call is **not**
well-formed, the other that the ordinary call still is. Either alone would pass
against a degenerate definition — an alias for `uint32_t` fails the first, an
`explicit` constructor fails the second — so the pair is what makes the check
mean something.

**Enqueue order is the implementation's to keep; the id does not imply it.**
`drain()` requires enqueue order, and `QueueItem::id` does not supply it. All
three shipped implementations mint ids that increase with insertion — an
in-memory counter, a file offset, SQLite's `INTEGER PRIMARY KEY
AUTOINCREMENT` — so each satisfies `drain()` by presenting rows ordered by id.
That is a property of those three stores, not of the type: `uint64_t` neither
promises monotonicity nor rules out an id minted from a GUID, a content hash,
or a sharded sequence, and a store that reuses the id of a removed row does not
order correctly either. An implementation over such a store carries its own
insertion sequence and orders on that. For an ORM-backed queue the ordering is
a *choice* rather than the only option available; the ordering is asserted by
`tests/offline_queue_conformance.hpp`, so getting it wrong fails there rather
than in production.

Both `enqueue` overloads, `drain`, `size`, and `maxDepth` are `[[nodiscard]]`
on the interface and on every shipped override (`InMemoryOfflineQueue`,
`FileOfflineQueue`, `SqliteOfflineQueue`) — each returns the one piece of
information the call exists to produce (the item's id, the snapshot, the
count, the cap), and silently discarding it is always a caller mistake rather
than a legitimate fire-and-forget use, so the compiler flags it instead of
leaving it to be noticed at runtime.

#### Depth bound and overflow policy

`IOfflineQueue` has no depth bound by default — `maxDepth()` returns
`std::nullopt` and `enqueue()` never rejects an item on capacity grounds
unless a concrete queue is constructed with an explicit bound. Every shipped
implementation (`InMemoryOfflineQueue`, `FileOfflineQueue`,
`SqliteOfflineQueue`) takes an `std::optional<std::size_t> maxDepth =
std::nullopt` constructor parameter; passing a value turns on
enforcement for that instance.

**Policy: reject-newest.** Once a bounded queue holds `maxDepth()` items, a
further `enqueue()` throws `OfflineQueueFullError` instead of admitting the
new item — the queue never silently evicts an older item or invokes an
app-defined eviction callback:

```cpp
/// Thrown by enqueue() when the queue is at its configured maxDepth().
struct OfflineQueueFullError : std::runtime_error {
    OfflineQueueFullError(std::size_t maxDepth, std::size_t currentSize);
    std::size_t maxDepth;     // the configured capacity that was reached
    std::size_t currentSize;  // pending items at the time of rejection
};
```

`maxDepth`/`currentSize` are equal for a well-behaved implementation; both are
carried on the exception so a caller can log or branch on the numbers without
re-querying the queue. Immediately before throwing, each implementation emits
the `queueOverflow` counter metric with the rejection-time size as its value
(see [observability.md](../core/observability.md)).

Per-implementation notes:

- **`InMemoryOfflineQueue`** checks capacity on its owner, before the deque
  `push_back`. It has no idempotency-key dedup at all, so there is
  no dedup-hit-vs-capacity ordering question here.
- **`FileOfflineQueue`** runs its keyed-dedup scan *first*; the
  capacity check sits after it, before `appendPut`. A dedup hit (a re-enqueue
  of an already-pending key) therefore always succeeds and returns the
  existing id, even on a full queue — it inserts nothing new, so there is
  nothing to reject.
- **`SqliteOfflineQueue`** checks capacity before attempting either INSERT path
  (empty-key and keyed), against the number of rows it tracks rather than one it
  counts each time (see "The tracked depth" under
  [`SqliteOfflineQueue`](#sqliteofflinequeue)). A count whose step does
  not return a row (a locked database, an I/O error) throws
  `SqliteOfflineQueueError`, from the check and from `size()` alike: a column
  read without a row is undefined and reads as 0, which would report an empty
  queue and admit an enqueue past the cap. For the keyed path,
  this means the check runs *before* the `INSERT ... ON CONFLICT ... DO
  NOTHING` can resolve to a dedup hit — a re-enqueue of an already-queued key
  can be rejected if the queue happens to be full at that moment, even though
  it would have inserted nothing. This is a deliberate, documented
  conservatism: avoiding it would require a second round trip (insert
  speculatively, then check whether it was actually a no-op conflict) purely
  to special-case a narrow situation (re-enqueuing an already-queued
  idempotency key while the queue is simultaneously full).

`maxDepth` is a per-construction parameter, not persisted in the file or
database — a host that reopens `FileOfflineQueue`/`SqliteOfflineQueue` over
the same path must pass the same `maxDepth` argument again to keep the same
cap enforced; nothing on disk remembers it.

### `InMemoryOfflineQueue`

In-memory implementation of `IOfflineQueue`,
`InMemoryOfflineQueue(IExecutor& owner, std::optional<std::size_t> maxDepth = std::nullopt)`.
Items live in a `std::deque<QueueItem>` that belongs to the owner. Ids are monotonically
increasing. Overrides `setAttempts` to update the in-deque item, so the
attempt count is current for as long as the queue object lives — but it has
no persistence, so a process restart still resets it to `0`. Suitable for
testing and applications that do not require persistence across restarts.

### `FileOfflineQueue`

Reference append-only, NDJSON-backed `IOfflineQueue` (`file_offline_queue.hpp`) that persists `payload`,
`idempotencyKey`, and `attempts` across process restarts with **no extra dependency** — it ships in the default `morph`
target alongside `InMemoryOfflineQueue`. Each mutation (`enqueue`, `markDone`, `setAttempts`, `setIdempotencyKey`)
appends one JSON line (see [the record format](#the-record-format)) and immediately `fflush`+`fsync`s it. The line is
written with `detail::EscapingWriteOpts` (mirroring `morph::wire::detail::EscapingWriteOpts`, `core/wire.hpp`) so a raw
ASCII control byte in `payload`/`idempotencyKey` round-trips instead of producing invalid JSON that breaks replay on
the next open — or, alongside an escaped `\`/`"` in the same string, JSON glaze's writer silently corrupts before it
ever reaches disk. On open, the file is replayed last-write-wins-per-id and rewritten in compacted form — this both
bounds file growth and heals a torn trailing line left by a crash mid-write, tolerating it the same way `FileActionLog`
does (an *unterminated* trailing line that does not read is logged and skipped; a malformed line that ends in its
newline, the last one included, is genuine corruption: the open throws `FileOfflineQueueError`, and the file stays as
it is). A torn write has no newline, because a record and its newline are written together, so a complete line that
does not read was damaged later, and skipping it would drop an item nobody was told about. A carriage return before the
newline is ignored. New ids resume from the highest id ever seen in the file (including tombstoned ones), so a fresh
item never collides with an old tombstone — and because compaction drops every tombstone, that high-water mark is
carried across each rewrite explicitly, as a trailing `"done"` record for the mark itself (emitted only when it exceeds
every surviving id, so it can never delete a row a `"put"` line above just restored). Recording it as a `"done"` needs
no reader change: `load()` already raises the mark for every id it reads, and erasing an absent id is a no-op. Without
it the mark would regress to the highest *surviving* id on the second restart — enqueue 1 and 2, `markDone(2)`, restart
(compacts to just id 1), restart again, and the next `enqueue()` would reissue id 2, the id of a completed and
acknowledged item. Mutations also raise rather than swallow I/O failures: a short write or a failed `fflush`/`fsync`
throws, since every mutation is documented as a committed transaction by the time the call returns.

A **failed write is rolled back before it throws**. The file is
opened `"a"`, so a partial line's bytes sit exactly where the next `writeLine`
would resume, with no separating newline — the two merge into a single line that
`load()` tolerates only while it remains the *trailing* one, and stops
tolerating the moment a further append pushes it into an interior position,
where a malformed line is genuine corruption and is rethrown.

The rollback is wired to **all three** failure points, not only the short
`fwrite`. A queue record is a few hundred bytes, far under `BUFSIZ`, so `fwrite`
is a `memcpy` into the stdio buffer and returns the full count even on a full
disk; the `write(2)` that actually fails happens inside the following `fflush`.
Wired to the short-write branch alone, the rollback would never run for the
*common* manifestation of `ENOSPC`. `writeLine` records the offset before writing and
rolls back on a short `fwrite`, a failed `fflush`, or a failed `fsync` alike —
the last of those because a mutation is documented as committed once the call
returns, so a caller told the enqueue failed must not find it replayed after a
restart.

`morph::core::rollBackShortWrite` flushes before it truncates and truncates
nothing if that flush fails; it also clamps to the file's real size, so it can
only ever shrink. `docs/spec/core/file_io_ops.md` has the full reasoning —
briefly, `ftell` on a buffered stream runs ahead of the on-disk size, and
`resize_file` **grows** a file when asked for an offset beyond its end, so a
naive rollback would pad the queue with NUL bytes instead of trimming it.

**A rollback that could not truncate ends the handle's life.** `writeLine`
latches `rollBackShortWrite`'s `RollBack::torn` result and throws from every
subsequent call, naming the reason and pointing at a reopen. Without that latch
the partial record is still at the end of the file, and the *next* successful
enqueue concatenates onto it with no separating newline — moving the damage out
of the trailing position `load()` tolerates and into an interior one that makes
the next open throw a parse error, taking the whole backlog with it. Refusing
later writes keeps the torn record trailing, which is exactly the shape the next
open's `load()` skips and `compact()` rewrites away. See
[file_io_ops.md](../core/file_io_ops.md), "Rolling back a short write".

**No constructor-time `repairTornTail`.** Running it before `load()` looks like
a way to heal an interior merge from a doubled-up short write. It cannot do
that — it only trims bytes after the final newline, and says so itself — and it
would cost two things: it would be the constructor's only file mutation able to
run *before* `load()` throws, breaking the guarantee that a failed construction
leaves the file byte-identical, and it discards a complete final record whose
only missing byte is the trailing newline, wiping the file outright when that is
the only line. What prevents the doubled-up short write is the rollback above;
`load()` + `compact()` heal an ordinary torn tail. `FileActionLog` does call it,
from its own constructor, where its trimming rule is part of that class's
contract.

`compact()` additionally fsyncs the **containing directory** after its
`rename()`: the fsync on the temporary file makes the compacted
*data* durable and says nothing about the directory entry that now names it
`_path`. A directory fsync the platform or mount cannot perform is logged at
`warn` and construction continues; only a genuine I/O failure throws. See
`docs/spec/journal/journal.md`, "Directory durability", for why that split
exists and which cases fall on each side.

Mutations are also ordered **durable-first**: `markDone()` appends the tombstone
before erasing from `_items`, and `setAttempts()` writes before updating memory.
The reverse order would let a throwing append leave the item gone from memory
with no tombstone on disk, so this process never replays it and a restart
resurrects and re-applies it; durable-first fails the other way, replaying once
too often at worst, which `idempotencyKey` exists to absorb.

An **unreadable** queue file is not an empty queue. `load()` reads with its own
`ifstream`, and the constructor calls `compact()` immediately after — which
rewrites the file from whatever `load()` produced. A failed open or a mid-file
read error would therefore commit an empty set over the real backlog, with the
constructor returning normally and the queue reporting no pending work. Both
throw instead, so `compact()` cannot run on a load that did not succeed. A
keyed `enqueue`'s dedup is a linear scan over pending items — fine at modest
queue depths; `SqliteOfflineQueue` is the index-backed alternative for
high-volume keyed enqueues. Not safe for multiple processes to open the same
path concurrently.

#### The record format

One JSON object per line. `op` names what the line does, and the set is closed:

| `op` | Other keys | Written by | Effect on replay |
|---|---|---|---|
| `"put"` | `id`, `payload`, `idempotencyKey`, `attempts` | `enqueue`, `setIdempotencyKey`, compaction | Inserts the item, or replaces all of it |
| `"done"` | `id` (and the other three, empty) | `markDone`, compaction (the id high-water mark) | Removes the item; nothing if it is absent |
| `"attempts"` | `id`, `charged` | `setAttempts` | Sets the item's `attempts` to `charged` and keeps the rest; nothing if it is absent |

- A failed replay must cost a record of fixed size: `setAttempts` never writes
  the payload again. A refused drain of *n* items would otherwise double the
  file.
- Records apply in file order. The count of an item is what the last `"put"` or
  `"attempts"` line for it says.
- Compaction must write only `"put"` and `"done"` lines: each count is folded
  into its item's `"put"`. A file therefore holds `"attempts"` lines only from
  the process that appended them until the next open.
- A whole line with an `op` outside the table, or an `"attempts"` line without
  `charged`, must refuse the file with `FileOfflineQueueError`, wherever it
  stands, and leave the file as it was. A line that parses was written whole, so
  it is not the torn tail that replay skips, and it is never read as the nearest
  known operation.
- An `"attempts"` line cut short by a crash is a torn trailing line like any
  other: it is skipped, and the item keeps its payload and its previous count.
  The replay it counted may then be tried once more than the budget allows.

**Files written before the `"attempts"` record existed** hold only `"put"` and
`"done"` lines and load unchanged, including the whole `"put"` line such a build
wrote for each attempt.

**A build that does not know the `"attempts"` record** must not lose a payload to
it. Such a build reads every `op` other than `"done"` as a `"put"`, and a `"put"`
without a payload would blank the item. It also refuses a line with a key it does
not know, which is why the count is called `charged` and not `attempts`:

- If the file's *last* line is an `"attempts"` record, it is taken for a torn
  tail: skipped with a warning, and that one count is lost.
- If any other line is one, the constructor throws `FileOfflineQueueError` and
  leaves the file byte-identical. Opening the file once with a build that knows
  the record compacts it, after which the older build reads it.

A host that can roll back to an older build while its queue holds refused items
therefore opens the queue with the newer build once before it rolls back.

The constructor takes the queue's owner first ([One owner](#one-owner)) and an
optional `morph::core::FileIoOps` parameter after the path
(`FileOfflineQueue(IExecutor& owner, std::filesystem::path, morph::core::FileIoOps = {}, std::optional<std::size_t> maxDepth = std::nullopt)`) — the
same test-only fault-injection seam `FileActionLog` uses (see
`docs/spec/journal/journal.md`): the raw `fwrite`/`fflush`/`fsync`/`fopen`
calls this class makes, as an injectable strategy defaulting to the real
syscalls. A normal caller never passes one.

### `SqliteOfflineQueue`

Reference SQLite-backed `IOfflineQueue` (`sqlite_offline_queue.hpp`), built
only when the host opts in via the `MORPH_BUILD_OFFLINE_SQLITE` CMake option
(default `OFF`; resolved through CMake's bundled `FindSQLite3` module against a
system SQLite3 package, not through `vcpkg.json`, so the default build and its
dependency graph are unaffected). Backed by one table:

```sql
CREATE TABLE IF NOT EXISTS morph_offline_queue (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    payload         TEXT    NOT NULL,
    idempotency_key TEXT    NOT NULL DEFAULT '',
    attempts        INTEGER NOT NULL DEFAULT 0,
    enqueued_at     INTEGER NOT NULL
);
CREATE UNIQUE INDEX IF NOT EXISTS ix_queue_idem
    ON morph_offline_queue(idempotency_key) WHERE idempotency_key <> '';
```

`enqueued_at` is milliseconds since the Unix epoch, read from the
`core::platform::IWallClock` passed as the constructor's last parameter (the
system clock by default; borrowed, so it must outlive the queue). Nothing in the
queue reads it back; it is there for a human or a tool inspecting the database.

**The path reaches SQLite as UTF-8.** `sqlite3_open()` takes a UTF-8 file
name, so the constructor passes `path.u8string()`, never `path.string()`: on
Windows `string()` converts to the active ANSI code page, which opens a
differently named file for a non-ASCII path, or throws `std::system_error` for
a character the code page cannot hold. The name read back from
`sqlite3_db_filename` is decoded as UTF-8 the same way.

Construction never leaks the SQLite connection: once `sqlite3_open()` has
succeeded, a failure in one of the schema-setup statements above closes `_db`
before rethrowing, rather than leaving a live handle behind with no
`SqliteOfflineQueue` object left to close it in its destructor. A caller can
therefore treat a thrown constructor as leaving no resource open, exactly as
if construction had failed at `sqlite3_open()` itself.

`id` is `AUTOINCREMENT`: ids are never reused, and a re-opened queue
re-presents each row under its **stored, stable** id — restarting does not
renumber existing rows. (`QueueItem::id` is still queue-local per the general
contract above; cross-restart identity is carried by `idempotencyKey`, not
`id`.) The partial unique index gives insert-time dedup for a non-empty
`idempotencyKey` — a re-enqueue of the same key is a no-op that returns the
existing row's id; empty keys are exempt and are never deduplicated, matching
`InMemoryOfflineQueue`. `drain()` never deletes, so a crash between `drain()`
and `markDone()` loses nothing; every write is its own committed statement
under `PRAGMA journal_mode=WAL`. Every statement runs on the queue's owner,
which is how the write path and the drain/replay path share it
([One owner](#one-owner)).

**Statements live as long as the queue.** Each of the queue's statements is
compiled on its first use and kept until the queue is destroyed, so a mutation
costs its own work and not a parse. Every run resets the statement and clears its
bindings on every exit, a throwing one included: a `SELECT` left on a row would
hold a read transaction, and the write-ahead log could not be checkpointed past
it. When another connection changes the schema, SQLite recompiles a statement by
itself on its next run; if that fails, the run throws `SqliteOfflineQueueError`.
The destructor finalizes the statements and the connection closes with the last
of them.

**The tracked depth.** A bounded queue must admit exactly what it would admit if
it counted the table's rows before every enqueue, and must not count them each
time. It counts once, at the first capacity check, and then follows its own
inserts and deletes by the rows each reports as changed: a deduplicated enqueue
and a `markDone` for an unknown id change nothing.

The file can have other writers: a second queue over the same path, another
process, a person with a SQL shell. `PRAGMA data_version` changes exactly when
another connection has committed, so each capacity check reads it first and counts
again if it moved. It is read *before* the count, so a commit that lands between
the two causes one count too many and never a stale one. Two states make the
depth unknown, and the next check counts: before the first check, and after an
insert or delete that threw.

The check and the insert are two statements, not one transaction. Two writers on
one file can therefore both pass the check for the last free place, and exceed
`maxDepth` by one item per additional writer. `size()` always counts.

**Durability settings, set once at construction**, in this order — the order is
load-bearing:

| Order | Pragma | Value | Why |
|---|---|---|---|
| 1 | `busy_timeout` | `busyTimeout` ctor param, default 5000 ms; SQLite takes a 32-bit count, so a longer one is its maximum, about 24 days, and a negative one is 0 | Must come **first**: converting a database to WAL needs an exclusive lock, so `journal_mode=WAL` is itself a `SQLITE_BUSY` candidate. Set last, the multi-opener case it exists for fails exactly as if it were unset (measured: 12 ms to throw "database is locked" with no timeout, against a full 1001 ms wait with a 1000 ms timeout set first). |
| 2 | `synchronous` | `Synchronous` ctor param, default `normal` | Before `journal_mode`, and unconditional: SQLite's rollback-journal default is already `FULL`, and it is WAL that lowers it to `NORMAL`. Setting it first means the level holds whether or not WAL takes. |
| 3 | `journal_mode` | `WAL` | Read back and **warned about**, not enforced. |

`synchronous` defaults to `NORMAL`, which is SQLite's own recommendation under
WAL and can lose only the most recent commits — something this queue's
at-least-once delivery plus `idempotencyKey` dedup already absorb. `FULL` is
available (`Synchronous::full`) and costs roughly **18x per mutation**
(measured: ~0.08 ms to ~1.44 ms, NVMe/btrfs, SQLite 3.53.4). Every mutation here
is its own commit and `SyncWorker::run()` calls `markDone`/`setAttempts` once
per drained item, so a 200-item drain goes from ~16 ms to ~290 ms — all of it
on the queue's owner, where it also holds up the producer's `enqueue()`.

The `journal_mode` read-back exists because `sqlite3_exec` discards the row a
`PRAGMA` returns, so a **silent fallback** would otherwise go unnoticed: WAL
needs shared memory, which `:memory:` and the temp/`""` spellings do not have
(they report `memory`) and which NFS, CIFS/SMB and some overlay, 9p and Docker
mounts do not provide (they report `delete`). Construction re-reads the pragma
through a prepared statement and **logs a warning** if it is not `wal`;
`journalMode()` exposes what it got.

It deliberately does **not** throw. None of those modes is less durable than WAL
once `synchronous` is set above — and throwing would make the queue
unconstructible on an NFS home directory, which a client that builds the queue
from a user-supplied path reaches.

`busy_timeout` buys a wait, not a guarantee: one owner running every statement
makes `SQLITE_BUSY` unreachable for a single instance, so the timeout matters
only when something else has the database open — and the wait then happens *on
the owner*, holding up every other caller of the instance, a Qt GUI thread
included. Pass `std::chrono::milliseconds{0}` to restore fail-fast.

Construction also **fsyncs the containing directory** once, after
`sqlite3_open()` and every schema statement succeed. `sqlite3_open()` creates
`_path` (and, once WAL took, its `-wal`/`-shm` siblings) if absent; SQLite's own
fsyncs cover those files' *contents*, never the directory entries naming them.
Same split as the file-backed queues: unsupported warns, a genuine failure
throws. The optional `morph::core::FileIoOps` parameter (after `maxDepth`) exists to reach
that branch from a test and is used for `syncPath` **only** — every other SQLite
interaction goes through the C API directly.

*Which* directory is asked of SQLite, via `sqlite3_db_filename(db, "main")`,
rather than derived from the constructor's `path`. `:memory:`, `""` and the
`file::memory:` URI spellings open no file at all and have an empty
`parent_path()`, which `FileIoOps::syncPath` resolves to `"."` — so deriving it
from `path` would fsync the *process's current working directory* and report the
result as this queue's: a warning naming a database that is not on disk wherever
a directory fsync is unsupported, and a refusal to construct an in-memory queue
at all wherever that fsync genuinely fails. `sqlite3_db_filename` reports an
empty name for exactly those spellings, so an empty result means "no backing
file, nothing to sync" and the step is skipped.

**A NUL byte inside a payload or idempotency key survives a round trip.**
`payload` and `idempotencyKey` are opaque strings whose serialisation the caller
owns, so an embedded NUL is legitimate. Both halves truncate at the first one
unless this is handled: `sqlite3_bind_text` with length `-1` tells SQLite to
measure to the first NUL, and a `std::string` constructed from the bare
`const char*` stops there too. Writes therefore pass an explicit `value.size()`
(throwing if it exceeds `INT_MAX`, which the `int` parameter cannot represent)
and reads use `sqlite3_column_bytes()` for the
stored length.

## Ownership: who enqueues

**The queue is passive.** `IOfflineQueue` exposes `enqueue` / `drain` /
`markDone` and nothing else — it has no notion of a backend, a transport, or a
"failed request." It never fills itself. The framework supplies no transport
layer that would notice a write failed and drop it into the queue, so
**detecting an offline/failed `execute()` and calling `enqueue()` is the
application's job.**

The seam is on the *write path*, not inside `morph::offline`. A host that wants
offline durability wraps its own dispatch:

```cpp
// Application code — the framework does not write this for you.
void submit(const MyAction& action) {
    if (!monitor.isOnline()) {              // known offline: don't even try
        queue.enqueue(serialise(action));
        return;
    }
    try {
        bridge.execute(action);             // attempt delivery
    } catch (const std::exception&) {       // delivery failed at the edge
        queue.enqueue(serialise(action));   // trap it into the queue
    }
}
```

That free function is app-layer by design, not by omission:
`examples/IMPLEMENTATION.md` rule 1 would otherwise keep this code inside a
model, and
[Disposition: app-layer by design](#disposition-app-layer-by-design-the-rule-1-carve-out)
below is the recorded carve-out that puts it here.

`SyncWorker` closes the loop on the *read path*: on reconnect it `drain()`s the
same queue and replays each payload. The two halves share one `IOfflineQueue`
instance (see [End-to-end integration](#end-to-end-integration)) — the
application owns the "enqueue on failure" half, the framework owns the "drain
and replay" half. Neither `NetworkMonitor` nor `ReconnectCoordinator` enqueues
anything; they only *observe* and *sequence*.

Because the framework never calls `enqueue`, the serialisation format is
entirely the caller's (`QueueItem::payload` is an opaque `std::string`), and it
is the caller's responsibility that the same format round-trips through the
`SyncWorker::ReplayFunction`.

### Disposition: app-layer by design (the rule-1 carve-out)

The example above puts domain-adjacent code in a free function at the dispatch
site. `examples/IMPLEMENTATION.md` rule 1 would otherwise forbid exactly that
placement — "nothing domain-shaped may live in presenters, QML, `main()`, or
free functions." The placement is deliberate, and this section is its recorded
disposition, so a reader who finds
`if (!monitor.isOnline()) queue.enqueue(...)` outside a model knows it is a
sanctioned exception rather than an oversight.

**Rule 1 is not being overridden here; it fired.** Its final clause is "If
logic can't be expressed in a model, that is a finding," and that document's
prime directive says the same of the framework itself. This carve-out *is*
that finding's outcome, not an argument that the rule is wrong.

**Why a model cannot host it.** `enqueue()` is the write path's last act before
the wire, taken precisely when the wire is unavailable. In the canonical wiring
this file and [ARCHITECTURE.md](../../ARCHITECTURE.md) both show, the client keeps an in-process
`LocalBackend`, so a client-side model does exist and could in principle own
the decision. On a **remote deployment** — models behind a server, reached over
a `Bridge` — it does not: the one machine that must decide "queue this instead
of sending it" is the one machine with no model on it. morph offers no seam
there, and none of the framework's own offline types fills the gap: neither
`NetworkMonitor` nor `ReconnectCoordinator` enqueues, and the queue stays
passive by design (above).

**What the carve-out covers, and what it does not.**

| Belongs in the write-path seam | Stays in the model |
|---|---|
| Probing `NetworkMonitor::isOnline()`, or catching a failed `execute()` | Validating and authorizing the action (`Context::principal`) |
| Minting the idempotency key, serialising the payload, calling `enqueue()` | Deduping the replayed op against the journal |
| Surfacing queue depth to the UI | Classifying a stale base version as a conflict |
| Client-local bookkeeping that keeps *this client's own* queued items consistent — e.g. a per-entity version ledger so a second offline edit chains onto the first rather than colliding with it | Everything the payload *means* once it lands: replay re-dispatches it as an ordinary typed action |

The last row of the left column is the sharp edge: it is genuinely
domain-shaped, and the carve-out sanctions it only in a **dedicated app-layer
write-path class** — never in a presenter, a QML bridge, or `main()`. The
domain semantics of the queued action never move out of the model; only the
decision to queue it, and the client-local state that decision needs, live in
the seam.

**Reference shapes in the ladder.**

- `examples/lims/lab/include/lims/lab/offline/field_outbox.hpp` — the reference for the
  domain-shaped half. A plain, non-Qt, app-layer class that stamps each queued
  capture with a base version from its own local ledger and advances that
  ledger on enqueue, so a client's second offline edit chains onto its own
  pending first edit. Replay still goes through the model
  (`SampleModel::execute(QueuedCapture)`), which owns validation, authorization
  and conflict classification.
- `morph::ui::QueueingDispatcher` (`include/morph/ui/queueing_dispatcher.hpp`)
  — the transport-shaped half, in the framework: a document mutation marked
  `"offline": "queue"` that cannot reach the server is held and replayed in
  order on reconnect. Nothing there is domain-shaped. Anything with a domain
  invariant in it belongs in a `FieldOutbox`-shaped class instead.

**Scope, and when to revisit.** This is the "explicitly dispositioned in the
spec as app-layer by design" branch of `examples/IMPLEMENTATION.md`'s promotion
rule, for the domain-shaped version chaining, which has **one** occurrence
(lims' outbox). The transport-shaped half for a document's mutations is
`QueueingDispatcher`'s. A second rung independently growing its own version
ledger is the trigger to reopen the question of a framework-owned one — a
standing disposition must not become the reason a reinvention goes
unexamined.

## SyncWorker

Replays queued actions from an `IOfflineQueue` on reconnect. Drains the queue
and calls a caller-supplied `ReplayFunction` for each item.

**One owner.** A worker belongs to the executor it is given, which must run one
task at a time — the coordinator's offline strand (`ReconnectCoordinator::strand()`)
or another `exec::OwnerStrand`. Its drain, its attempt counts and its
dead-lettering run only in that owner's tasks, so none of it has a lock.
Cross-thread surface: `run(replyExec)`, which posts the drain to the owner (or
runs it at once when already there) and delivers the answer on `replyExec`,
the caller's own executor — the `health(replyExec)` shape — and `stop()`, an
atomic flag. A caller never attaches to a completion owned by the worker's
strand, so it never has to post into that strand to wait for a drain.

### `SyncResult`

| Field | Type | Default | Purpose |
|---|---|---|---|
| `successful` | `int` | `0` | Items replayed and removed from the queue. |
| `failed` | `int` | `0` | Items that were delivered, refused, and remain in the queue for retry — each having spent one attempt. |
| `undelivered` | `int` | `0` | Items whose replay never reached the peer. They remain queued with their attempt count unchanged. Items left queued by a run are `failed + undelivered`. |
| `deadLettered` | `int` | `0` | Items that exhausted their retry budget and were dropped — handed to the `DeadLetterSink` if one is set, otherwise logged at `morph::log::LogLevel::error`. |

### `SyncWorker` API

| Member | Signature | Notes |
|---|---|---|
| `ReplayOutcome` | `enum class { Succeeded, Rejected, Undelivered }` | What one replay achieved. `Undelivered` charges nothing (see below); `Rejected` is what a `ReplayFunction`'s `false` maps to. |
| `DetailedReplayFunction` | `std::function<ReplayOutcome(const std::string&)>` | The three-outcome replay callable. The only form that can report `Undelivered`. |
| `ReplayFunction` | `std::function<bool(const std::string&)>` | Two-outcome callable. `true` → `Succeeded`, `false` → `Rejected`. Throwing is treated as `Rejected`. |
| `DeadLetterSink` | `std::function<void(const QueueItem&)>` | Invoked with the exhausted item, just before it is removed, when an item hits the retry cap. Optional — default unset. |
| ctor | `SyncWorker(exec::IExecutor& owner, IOfflineQueue&, ReplayFunction, DeadLetterSink = nullptr)` | References the owner, the queue and the replay callable; the sink is an optional last argument. `owner` must run one task at a time. A drain `run()` posts refers to the worker, so the worker must outlive it: destroy the worker once every `run()` has settled, or after its owner is closed. |
| ctor | `SyncWorker(exec::IExecutor& owner, IOfflineQueue&, DetailedReplayFunction, DeadLetterSink = nullptr)` | Same, taking the three-outcome callable. The two overloads are unambiguous — `ReplayOutcome` is a scoped enum, so neither return type implicitly converts to the other. The boolean overload adapts into this one, so the drain implements a single contract. |
| `run(replyExec)` | `Completion<SyncResult> run(exec::IExecutor& replyExec)` | Drains the queue and replays each item, on the owner: at once when called on it, posted after any drain posted before it otherwise. Returns a `Completion` settled on the owner and delivered on `replyExec`, where its callbacks run. A drain that finds `stop()` was called before it started resets the flag and answers an empty result. Emits the `queueDepth` metric once, with the drained item count, before replaying (see [observability.md](../core/observability.md)). |
| `stop()` | `void stop()` | Callable from any thread. Signals an in-progress drain to stop after the current item. A drain clears the flag at its start — but a `stop()` landing *during* a drain leaves it set on return, so the next drain takes its early-out and drains nothing; work resumes on the one after that. |

**Retry & dead-letter (hard-coded cap, durable count):**

- Each item is retried up to **5 cumulative attempts**. The count is seeded
  from the larger of the drained `QueueItem::attempts` and `SyncWorker`'s own
  in-memory count, so a queue that persists `attempts` (via `setAttempts()`)
  makes the budget survive a process restart; a queue that leaves
  `setAttempts()` as the default no-op keeps the count purely in-memory
  (it resets whenever a fresh `SyncWorker` is constructed).
- **Only a *delivered* failure spends an attempt.** `ReplayOutcome::Undelivered`
  leaves the item queued with its count untouched — the in-memory map and
  `setAttempts()` are both skipped, because a durable budget advanced on one
  side still walks the item towards the sink across a restart.

  This is the distinction the budget is spent on, and it is not a knob on the
  cap. Without it, a transport failure and a server-side rejection are charged
  identically, so five reconnect flaps — each replaying into a connection that
  drops before the server commits anything — exhaust the budget of every queued
  item and drop them all, through the same `DeadLetterSink` call and the same
  user-facing "could not be synced" state a genuine rejection produces. Work the
  server never saw is then reported as work that could not be applied, and the
  payload is gone unless the host's sink persisted it. Two shipped conditions
  make that reachable rather than theoretical: `ReconnectCoordinator::onOnline()`
  holds the offline strand for the whole retry loop, so a flap back offline cannot
  preempt an in-progress replay; and nothing in the framework wires a
  `NetworkMonitor` transition to `SyncWorker::stop()`.

  A caller that cannot tell the two apart must report `Rejected`. "I don't know"
  is not `Undelivered`: reading it that way retries a genuinely poisonous
  payload forever, which is the failure the cap exists to bound.
- After every *charged* failure, the new cumulative count is written back
  through `setAttempts()` (a no-op unless the queue overrides it), so a
  persisting queue's next `drain()` — this run, or after a restart — sees the
  updated value.
- Items that fail their 5th cumulative attempt are dropped. If a
  `DeadLetterSink` is set, it receives the exhausted `QueueItem` (payload,
  idempotencyKey, final `attempts` count) instead of the default log line; if
  unset, the item is logged at `morph::log::LogLevel::error`. A throwing sink
  is caught and logged at the same level; the item is still removed.
- **An item whose budget is spent is not replayed again.** When its removal
  fails, or the process ends before it, the item is drained once more with its
  full count. It then goes to the sink again and is removed, without a replay:
  the host was told it is lost, and applying it afterwards would contradict
  that. A sink may therefore see one item twice; its `idempotencyKey` tells.
- **A dead-letter log line names the item, never its contents.** Either line
  (no sink, or a sink that threw) must hold the item's queue `id` and its
  payload's size in bytes, and must never hold any of the payload or the
  `idempotencyKey`. A queue holds what the user wrote, and a log is read more
  widely and kept longer than the queue; a host that needs the payload of a
  dead-lettered item sets a `DeadLetterSink`, which receives it whole. The
  sink's own exception text is not logged either, since a sink may quote the
  payload in it.
- A throwing **queue verb** (`drain`, `markDone`, `setAttempts`) is not caught
  per item: the shipped durable queues throw from them only when a write
  failed, and carrying on would charge or drop items against a store that is
  not recording it. The drain stops there and `run()`'s completion is
  **rejected with that exception** — on either path, drained at once or
  posted. What the drain did before it stays done. The completion always
  settles; a caller waiting on it never waits for ever.
- Items that succeed implicitly reset their attempt counter (they are removed).
- There are intentionally no public knobs on the retry cap itself — the
  framework guarantees obvious, safe defaults.

The per-item attempt counter lives in a `std::unordered_map<uint64_t, uint32_t>`
keyed by `QueueItem::id`, seeded from and written back to the queue as above.

`QueueItem::attempts` (durable retries) and `QueueItem::idempotencyKey` (dedup)
are complementary, not overlapping: `idempotencyKey` prevents an item from
being **double-applied** across the queue and journal replay paths;
`attempts` prevents an item from being **retried forever** across restarts.
Neither is enforced by the queue itself — `SyncWorker` and the replay
consumer act on them.

## Consistency model

The offline path publishes **no consistency guarantee stronger than the three
properties below**. Stating them is not flattering — comparable sync engines
publish causal+ or eventual consistency — but every one is already implied by
the rest of this document, and leaving them unstated invites a host to assume
more.

1. **Per-queue FIFO, best-effort.** `SyncWorker::run()` drains in enqueue order
   and attempts every item in the batch. A failure does **not** stop the run:
   the failed item is left queued for a later attempt and the loop continues to
   the next one (`sync_worker.hpp`). So there is no head-of-line blocking — and
   equally no guarantee that the order items *land* on the server matches the
   order they were enqueued, once any item has failed.
2. **No read-your-writes for a queued write.** An enqueued write is invisible to
   a subsequent read until it actually reaches the server. The queue holds an
   opaque payload; nothing replays it into the local model's state or shadows
   the read path with pending writes.
3. **No cross-client visibility without a re-read.** `subscribe<R>` fans out
   only to handlers on the same `Bridge` (one client process), so a result
   another client produced does not reach this client's subscribers — it is
   observed on this client's next read. See
   [GETTING-STARTED.md](../../GETTING-STARTED.md), "Instance subscriptions are
   best-effort and in-process". A `ui::Session` with a
   `watcher` is the exception at the UI layer: the server tells it which
   records changed, and it re-reads them itself (`docs/spec/ui/interpreter.md`,
   the query cache). A replayed write's effects reach that cache the same way,
   as an event, because the server does not leave the caller out of its
   fan-out. Events missed while disconnected are not replayed: on reconnect the
   session re-sends its watch set and marks every entry stale, which covers them.

None of these is a defect to fix; they are the shape of a queue that stores
opaque payloads and replays them through an ordinary action path. A host needing
stronger guarantees builds them above this layer — for instance by making writes
idempotent (see `idempotencyKey` above) and re-reading once a replay completes.

## Conflict resolution on replay

`morph::offline` has **no conflict-resolution machinery of its own.** Neither
`SyncWorker` nor `ReconnectCoordinator` knows what a payload means, so neither
can detect that a queued write was superseded by a change the backend accepted
while the client was offline. `SyncWorker`'s `ReplayFunction` sees only a
`const std::string&` and returns a `bool` (or, as a `DetailedReplayFunction`, a
delivery `ReplayOutcome`) — it has no channel to say "delivered, but the server
had a newer version" or "discarded as stale." **Conflict
detection and merge/discard are the model's responsibility**, and the seam the
framework provides for them is `Model::onBackendChanged()`, not `SyncWorker`.

There are therefore two distinct replay paths over the same `IOfflineQueue`,
and a host picks one:

- **`SyncWorker` path** — the framework replays each payload through an opaque
  `ReplayFunction` with the built-in retry/dead-letter policy above. Fits a
  fire-and-forget queue of writes that either land or are retried; the replay
  function returns only success/failure.
- **Model `onBackendChanged()` path** — when the backend switches, `Bridge`
  reconstructs each model on the new backend and fires `onBackendChanged()` on
  that fresh instance (see `bridge.md`). A model that holds a reference to the
  shared `IOfflineQueue` can `drain()` it inside `onBackendChanged()`, decide
  what each item becomes, and `markDone()` it. This is the path that supports
  **clean-replay / merge / discard** outcomes, because the model — not an
  opaque `bool` callback — decides.

  **Two limits on this seam, both structural.** They do not stop the path
  working, but they decide *when* it can run and what it can consult:

  1. **It fires on the switch, and only `LocalBackend` implements it.**
     `Bridge::switchBackend` calls `notifyBackendChanged()` on the **new**
     backend, and `LocalBackend` (`backend.hpp`) is the only `IBackend` that
     implements it — `SimulatedRemoteBackend` (`remote.hpp`), `SocketBackend`
     (`net/socket_backend.hpp`) and `QtWebSocketBackend`
     (`qt/qt_websocket_backend.hpp`) are all `override {}`. So the hook runs
     when a client switches **to** the local backend — going *offline* — and
     does **not** run on reconnect to a remote backend. A host that wants
     replay to happen on reconnect cannot get it from this hook alone as the
     backends stand; it drains at a moment of its own choosing, or uses the
     `SyncWorker` path.

     This also means "classify each item against the now-reachable backend"
     would be the wrong instruction: at the moment the hook fires, the
     now-reachable backend is the local one.
  2. **It runs with no session.** `LocalBackend::notifyBackendChanged` posts
     the call without a `ScopedContext`, so `session::current()` is `nullptr`
     inside `onBackendChanged()` — see
     [session.hpp](../../../include/morph/session/session.hpp)'s note that a
     `Context` exists only during a dispatch. The model cannot identify who is
     replaying, and no code change to this hook would give it a *verified*
     principal: `LocalBackend` never consults an `IAuthorizer` at all, so the
     most it could ever carry is the client-asserted `Bridge::_defaultSession`.
     Replay on this path is therefore unauthenticated by construction; a host
     that needs an authenticated replay must perform it through an action on a
     remote backend, where `RemoteServer` authenticates.

A model on the `onBackendChanged()` path typically drives each drained item
through two caller-supplied hooks (as the conflict-resolution tests do):

1. A **conflict checker** `bool(const std::string& payload)` — `true` means the
   backend already holds a newer version that supersedes this queued write.
2. A **resolver** `std::string(const std::string& payload)`, consulted only for
   conflicting items — a non-empty result is a **merge** (apply the reconciled
   value), an empty result is a **discard** (drop the stale write). Non-
   conflicting items are a **clean replay**.

**Every drained item is `markDone()`d regardless of outcome** — clean replay,
merge, and discard all remove the item from the queue. Unlike the `SyncWorker`
path there is no retry or dead-letter here: the model handles each item exactly
once per backend switch, so it must not leave an item in a state that needs a
later attempt. This path also inherits `onBackendChanged`'s threading contract:
`Bridge::switchBackend` does not run `onBackendChanged()` inline on the caller's
thread — `LocalBackend::notifyBackendChanged` **posts** it onto the model's own
strand (the same per-`ModelId` serial queue `execute` uses). It therefore runs
single-threaded per model, never overlapping an `execute()` on that model, so a
model draining the queue and mutating its own counters there needs **no locking**
of its own state.

**The queue's owner is the executor the model runs on.** The drain and each
`markDone()` are synchronous calls made on the model's strand, and a queue
answers synchronously only on its owner ([One owner](#one-owner)). So a queue
drained on this path belongs to the executor the backend runs its models on,
and that executor runs one task at a time — a one-thread pool, as
`tests/test_conflict_resolution.cpp` uses, every backend the bridge switches
between sharing it. Over a multi-threaded pool there is no executor that is
both the queue's owner and where the model's strand runs: framework code has no
way to name one model's strand as an `IExecutor`, and `onBackendChanged()`
cannot await the completion overloads. A host on a pool replays through
`SyncWorker` instead. Because the drain is posted (asynchronous), it completes some
time *after* `switchBackend` returns; a test or host that must observe the
drained result waits for it (the conflict-resolution tests poll a model counter)
rather than assuming it finished synchronously. See
[bridge.md](../core/bridge.md)'s `switchBackend` for the exact posting mechanism.

The two paths are mutually exclusive per queue — a queue drained inside
`onBackendChanged()` and also handed to a `SyncWorker::run()` would be
double-processed. Choose the model path when replay outcomes are richer than
success/failure (conflicts, merges); choose `SyncWorker` when they are not and
you want the built-in retry budget.

## ReconnectCoordinator

Sequences the reconnect → activate → bind → replay steps when the network comes
back. All side effects are injected via `Deps`; the coordinator contains only
the retry loop, the ordering guarantees, and the abort checks. It performs no
I/O and owns no thread: it owns a strand over the executor it is given — the
*offline strand* — and `onOnline()` / `onOffline()` post their bodies there.

### `ReconnectOutcome`

| Enumerator | Meaning |
|---|---|
| `Reconnected` | Backend reopened, made active, context bound. Replay is invoked only if `shouldContinue()` still holds at that point — `Reconnected` can be returned without replaying. |
| `GaveUp` | Exhausted `maxAttempts` without a successful reconnect; stayed offline. |
| `Aborted` | `shouldContinue()` returned false (or threw) at the start of an attempt, before a reconnect succeeded. |

### `ReconnectCoordinatorConfig`

| Field | Type | Default | Purpose |
|---|---|---|---|
| `maxAttempts` | `int` | `10` | Max reconnect attempts per `onOnline()` call. |
| `retryDelay` | `std::chrono::milliseconds` | `2s` | Delay between failed attempts. |

### `ReconnectCoordinator` API

| Member | Signature | Notes |
|---|---|---|
| `Config` | `ReconnectCoordinatorConfig` | Alias. |
| `Deps` | struct | Injected side-effect callbacks (see below). |
| ctor | `ReconnectCoordinator(Deps, exec::IExecutor& executor, Config = {})` | Owns an `exec::OwnerStrand` over `executor` (a worker pool; it must outlive the coordinator). Non-copyable, non-movable. Null `Deps` members are logged via `morph::log::logError` in all builds; construction still succeeds. |
| `onOnline(replyExec)` | `Completion<ReconnectOutcome> onOnline(exec::IExecutor& replyExec)` | Posts the sequence below; the outcome is delivered on `replyExec`. See `onOnline()`. |
| `onOffline()` | `void onOffline()` | Posts `activateLocal` → `bindContext`. |
| `strand()` | `exec::IExecutor& strand()` | The offline strand: the owner to give a `SyncWorker` the `replay` step drives. |
| dtor | | Closes the offline strand: a sequence not yet started is dropped, one running on another thread is waited for. Not from inside a `Deps` callback. |

#### `Deps` struct

| Field | `std::function` signature | Purpose |
|---|---|---|
| `tryReconnect` | `bool()` | Attempt to (re)open the primary backend. Throwing → failed attempt. |
| `activatePrimary` | `void()` | Make the freshly-reconnected primary the active backend. Called once per successful `onOnline()`, after `tryReconnect()` succeeds. |
| `activateLocal` | `void()` | Switch the active backend to the local/offline one. Called by `onOffline()`. |
| `bindContext` | `void()` | Rebind per-connection/per-session context to the active backend. Called after every `activate*` step. Must not throw. |
| `replay` | `void()` | Replay the offline queue against the now-active primary. Typically calls `run()` on a `SyncWorker` owned by `strand()`, which then drains before `replay` returns. Called last in `onOnline()`. Throwing → the `onOnline()` completion is rejected with that exception; the primary stays active. |
| `shouldContinue` | `bool()` | Return `false` to abort the current `onOnline()` early (e.g. monitor reports offline mid-retry). Polled before each attempt and once more before replay. Throwing → `false`. |
| `sleep` | `void(std::chrono::milliseconds)` | Sleep between failed attempts. Tests substitute a no-op/counter; hosts wire to `std::this_thread::sleep_for`. |

`tryReconnect` and `shouldContinue` are guarded as the table says. Any other
dep that throws inside `onOnline()` — `activatePrimary`, `bindContext`,
`replay`, `sleep` — ends the sequence there, and the completion `onOnline()`
returned is **rejected with that exception**. The steps before it stay taken:
`activatePrimary` has already switched the backend by the time `bindContext`
or `replay` runs. The completion always settles; it is never left pending.

#### Ordering guarantees (the reason this class exists)

Within a successful `onOnline()`, the steps run in strict order:

1. `tryReconnect()` returns `true`.
2. `activatePrimary()` — make primary the active backend.
3. `bindContext()` — rebind per-connection/per-session state.
4. `replay()` — drain + replay the offline queue.

Step 4 MUST NOT run before step 3, and step 3 MUST NOT run before step 2.

#### `onOnline()`

```cpp
Completion<ReconnectOutcome> onOnline(exec::IExecutor& replyExec);
```

Posts the retry loop to the offline strand as one task, and returns at once.
The completion settles, on the strand, with the outcome, and is delivered on
`replyExec`: the caller's own executor, or `strand()` for a caller that does
not wait for the outcome. `onOffline()` has no outcome to deliver. For each attempt:

1. Check `shouldContinue()` — abort if false.
2. Emit the `reconnectAttempts` metric, then call `tryReconnect()` — skip to sleep if false.
3. On success: `activatePrimary()`, `bindContext()`, re-check
   `shouldContinue()` before `replay()`, return `Reconnected`.
4. Sleep `retryDelay` (except after the final attempt).
5. After `maxAttempts` failures, log a warning and return `GaveUp`.

Every return path also emits the `reconnectOutcome` metric once, tagged
`outcome` = `"Reconnected"` / `"GaveUp"` / `"Aborted"` (see
[observability.md](../core/observability.md)).

#### `onOffline()`

```cpp
void onOffline();
```

Posts `activateLocal()` then `bindContext()` to the offline strand. Idempotent
— safe to call when already local.

#### One owner

Every `Deps` callback runs on the offline strand. `onOnline()` and
`onOffline()` are callable from any thread — `NetworkMonitor`'s callbacks on the
I/O loop included, since they only post — and their bodies run one at a time,
in the order they were called: two `onOnline()`s never overlap, and an
`onOffline()` called during a reconnect runs after it, never between its
`bindContext` and `replay`. The strand's executor should be a worker pool, not
the I/O loop: the retry sleeps block the thread the task runs on.

## End-to-end integration

The four types compose into one pipeline. The rule that ties them together:
**the probe callback does no work of its own — it calls the coordinator, which
only posts to its offline strand over a worker executor, and the coordinator's
`replay` dependency runs `SyncWorker::run(replyExec)`, on a worker owned by that strand,
over the same queue the application enqueues into.**

```cpp
morph::exec::ThreadPoolExecutor worker{2};    // host's worker executor

std::unique_ptr<morph::offline::InMemoryOfflineQueue> queue;  // owned by the coordinator's strand, below
std::unique_ptr<morph::offline::SyncWorker> sync;             // built on the coordinator's strand, below

morph::offline::ReconnectCoordinator coordinator{{
    .tryReconnect    = [&] { return backend.reopen(); },
    .activatePrimary = [&] { bridge.switchBackend(makePrimary()); },
    .activateLocal   = [&] { bridge.switchBackend(makeLocal()); },
    .bindContext     = [&] { session.rebind(); },
    .replay          = [&] { (void)sync->run(coordinator.strand()); },  // <-- drains here, on the offline strand
    .shouldContinue  = [&] { return monitor.isOnline(); },
    .sleep           = [](std::chrono::milliseconds d) { std::this_thread::sleep_for(d); },
}, worker};

// The queue belongs to the strand the worker drains on. The application,
// on its own thread, enqueues through the completion form:
// `queue->enqueue(guiExec, payload).then(...)`.
queue = std::make_unique<morph::offline::InMemoryOfflineQueue>(coordinator.strand());
sync = std::make_unique<morph::offline::SyncWorker>(
    coordinator.strand(), *queue,
    [&](const std::string& payload) { return deliver(payload); });  // ReplayFunction

// The probe and callbacks run on the I/O loop, so the probe only reads a
// result it already has, and the callbacks call verbs that only post (see
// "NetworkMonitor callback constraint").
morph::offline::NetworkMonitor monitor{
    ioLoop,                                                      // exec::IoLoop, shared with the app's sockets
    [&] { return lastProbeResult.load(); },                      // ProbeFunction: bool(), non-blocking
    [&] { coordinator.onOffline(); },                            // posts to the offline strand
    [&] { (void)coordinator.onOnline(coordinator.strand()); },   // posts to the offline strand
};
```

Flow: the `bool()` probe drives `NetworkMonitor`'s state machine → on a
transition the callback calls `onOffline()` / `onOnline()`, which post their
bodies to the offline strand and return at once (nothing runs on the I/O loop)
→ a successful `onOnline()` calls `activatePrimary` → `bindContext` → `replay`,
and `replay` runs `SyncWorker::run(replyExec)`, which — on its owner — drains and
replays the `queue` the application filled on the write path ([Ownership: who
enqueues](#ownership-who-enqueues)) before `replay` returns.

### Reconciling with ARCHITECTURE.md's direct wiring

`ARCHITECTURE.md` shows a simpler wiring where the callbacks post
`bridge.switchBackend(...)` to the bridge's owner:

```cpp
morph::offline::NetworkMonitor monitor{
    myTcpProbe,
    [&] { gui.post([&] { bridge.switchBackend(std::make_unique<LocalBackend>(localPool)); }); },
    [&] { gui.post([&] { bridge.switchBackend(std::make_unique<SimulatedRemoteBackend>(*server)); }); }
};
```

Both are legitimate; they are different points on a spectrum:

- **Direct `switchBackend` — the minimal path.** No retry, no ordered
  replay, no abort-on-flap. `switchBackend` belongs to the bridge's owner
  executor, so the monitor's callbacks, which run on the I/O loop, post the
  switch to that owner rather than calling it inline. It does not replay a queue
  and has no `shouldContinue` guard.
- **`ReconnectCoordinator` — the ordered, tested path.** Use it when reconnect
  can *fail and need retries*, when replay must run strictly *after* activate +
  bind, and when a mid-retry flap-back-offline must abort cleanly. This is the
  path with the ordering invariant and the guarantees this file documents. Its
  sequences run on its own offline strand, off the I/O loop, precisely because
  the retry loop can run for seconds.

Rule of thumb: a demo or a backend switch with no pending writes can use direct
`switchBackend`; anything that must not lose queued writes on a flaky link uses
the coordinator, with `replay` driving a `SyncWorker` owned by its strand.

## Failure modes

The pipeline has several sharp edges that callers must design around. None are
bugs — they are consequences of the deliberately minimal contracts.

### No head-of-line blocking in replay

`SyncWorker::run()` does **not** stop at the first failing item. When the
replay reports `Rejected` (a `false` return, or a throw) it increments that
item's attempt counter — `Undelivered` leaves it untouched — and in either case
*continues to the next item*, replaying and `markDone`-ing later items that
succeed. Therefore **"enqueue order is preserved" holds only when every item
succeeds.** If item #2 fails and item #3 succeeds, #3 is delivered and removed
while #2 stays queued for a later `run()` — the backend sees #3 before a
subsequent retry of #2. Callers that need strict ordering across failures must
enforce it themselves (e.g. a replay function that refuses to process #3 until
#2 lands).

### Retry counter is in-memory unless the queue opts into persisting it

`QueueItem::attempts` carries the durable retry count, and `SyncWorker` seeds
its own counter from the larger of that field and its in-memory
`std::unordered_map<uint64_t,uint32_t>`, writing the updated count back
through `IOfflineQueue::setAttempts()` after every failed replay. Whether the
budget survives a restart depends entirely on the queue: `InMemoryOfflineQueue`
overrides `setAttempts()` to update its in-deque item (so a fresh `SyncWorker`
over the *same, still-alive* instance sees the persisted count — used to
simulate a restart in tests), but it does not survive the *process* exiting.
`setAttempts()`'s default is a no-op, so a queue that does not override it
always reports `attempts == 0` on `drain()`, and `SyncWorker`'s in-memory
count is the only thing tracking retries — it resets whenever a fresh
`SyncWorker` is constructed.
`FileOfflineQueue` and `SqliteOfflineQueue` both override `setAttempts()` to
write the count to disk, so the retry budget — and therefore dead-lettering —
genuinely survives a process restart when either is used as the
`IOfflineQueue` behind `SyncWorker`.

### `Reconnected` can be returned without replaying

`onOnline()` returns `ReconnectOutcome::Reconnected` after a successful
`tryReconnect` + `activatePrimary` + `bindContext`, but it re-checks
`shouldContinue()` *once more before `replay()`*. If that final check is false
(the backend went away again during activate/bind), **`replay()` is skipped and
the outcome is still `Reconnected`.** `Reconnected` means "we reconnected and
bound," not "the queue was replayed." A caller that keys off the outcome to
decide whether the queue is drained will be wrong in this window.

### First offline report is delayed, and `onOnline` never fires at startup

`NetworkMonitor`'s constructor arms the probe timer `probeInterval` from now,
so the first probe is at `t = probeInterval`, and `failureThreshold` consecutive
failures are needed to flip offline. **The earliest an `onOffline` can fire is
`probeInterval * failureThreshold`** — ≈15s at defaults (5s × 3). An app that is
offline from the very start still reports online for that whole window.
Separately, the monitor **starts in the online state**, and callbacks fire only
on *transitions*, so **`onOnline` never fires at startup** — there is no
online→online edge. Startup activation is the host's job (call `onOnline()` /
`activatePrimary` explicitly at boot if the backend is expected up).

### Null `Deps` construct successfully then fail when called

`ReconnectCoordinator`'s constructor only *logs* null `Deps` members (in all
builds, via `assertDepsNonNull` calling `morph::log::logError`); it does not
throw. Calling a null `std::function` throws `std::bad_function_call`, which is
handled like any other throwing dep: a null `tryReconnect` is a failed attempt
every time (`GaveUp`), a null `shouldContinue` ends every `onOnline()` as
`Aborted`, any other null dep rejects `onOnline()`'s completion when its step is
reached, and one thrown in `onOffline()` is logged by the strand. Nothing
terminates the process, so treat the logged error line at construction as the
clearest warning you get.

### `onOnline()` holds the offline strand for the entire retry loop

`onOnline()`'s task runs the whole loop — including every `sleep(retryDelay)`
— for up to `maxAttempts * retryDelay` (≈20s at defaults), and the offline
strand runs nothing else meanwhile. Because `onOffline()` runs on the same
strand, **a flap-back-offline cannot preempt an in-progress `onOnline()`**: its
task queues behind it, and the flap can only take effect through
`shouldContinue()` returning `false` at the next poll. Wire `shouldContinue` to the live monitor state
(`monitor.isOnline()`) so a flap is actually observed, rather than to a stale
snapshot.

## Limitations

Honest boundaries of the design:

- **Opaque `std::string` payload discards the typed-codec machinery.** The rest
  of morph moves typed actions through the wire codec (`wire.md`); the offline
  queue stores an opaque blob and hands an opaque blob to the replay function.
  Serialisation, versioning, and type-safety across the enqueue→replay boundary
  are entirely on the caller — the compiler will not catch a format mismatch.
- **Replay must be idempotent; the queue supplies a key but not enforcement.**
  `drain()` is non-destructive and `markDone` runs only *after* a successful
  replay, so a crash (or a `false` return) *after* the side effect has committed
  re-invokes `replay` on the same payload on the next `run()`. Retries and
  post-commit failures both re-run the payload. `QueueItem::idempotencyKey` gives
  a replay consumer a stable token to dedup on (including against journal
  replay — see [`idempotencyKey`: deduping against the journal](#idempotencykey-deduping-against-the-journal)),
  but the queue only *stores* it: it performs no dedup and gives no
  "exactly-once" guarantee itself. **The replay function MUST still be
  idempotent** — either intrinsically, or by checking the key — and the spec
  cannot enforce it.
- **Two durable reference queues ship, plus the in-memory default.**
  `InMemoryOfflineQueue` loses everything on exit and remains the default.
  `FileOfflineQueue` (NDJSON, no extra dependency, ships by default) and
  `SqliteOfflineQueue` (opt-in via `MORPH_BUILD_OFFLINE_SQLITE`) persist
  `payload`, `idempotencyKey`, and `attempts` across restarts. A host that
  needs a different store (a different SQL engine, a remote queue service)
  still writes its own `IOfflineQueue` — the interface remains the seam.
- **Dead-lettering has an optional recovery hook, but no built-in dead-letter
  store.** A poison item that exhausts its 5 cumulative attempts is
  `markDone`-d (dropped); if the host set a `SyncWorker::DeadLetterSink`, it
  receives the exhausted `QueueItem` (payload, idempotencyKey, final
  `attempts` count) instead of the default log line, so it can persist,
  forward, or re-enqueue the item into a separate dead-letter queue of its
  own. With no sink set, the item is dropped and only its id and size are
  logged (to `morph::log` at error level); its payload is gone.
  Either way, morph ships no concrete dead-letter store — the sink is the
  seam, not a built-in queue.
- **Null `Deps` are not rejected at construction** (see Failure modes) — a
  misconfigured coordinator fails when it is used, not at construction.
- **`onOnline()` holds the offline strand for the whole retry loop**, so
  responsiveness to a mid-retry state change is bounded only by the
  `shouldContinue()` poll cadence, and the retry sleeps occupy one thread of
  the coordinator's executor meanwhile.

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| Monitor probe interval | **Caller-chosen, default 5s** | Tunable per application; 5s is polite for most backends. |
| State transitions use thresholds | **`failureThreshold` / `onlineThreshold`** | A single failed probe does not flip state — hysteresis avoids flapping on transient blips. |
| Probe exceptions | **Swallowed, treated as `false`** | A crashing probe should not tear down the monitor; the host fixes the probe. |
| Callback exceptions | **Logged and swallowed; probing continues** | Same reasoning as the probe: `onOffline`/`onOnline` are host code run from the probe timer, and a throw let through would stop the monitor for good. |
| A `Completion` producer and a throwing host callable | **`SyncWorker::run()` and `ReconnectCoordinator::onOnline()` reject their completion with the exception** | A completion has no broken-promise behaviour, so a producer whose posted body throws must settle it itself, or the caller waits for ever. |
| Queue interface | **Minimal virtual interface (`IOfflineQueue`)** | Lets callers swap in SQLite, file-backed, or test queues without framework changes. |
| `drain` is non-destructive | **Items survive between `drain()` and `markDone()`** | Crash safety: a crash after `drain()` but before `markDone()` does not lose items. |
| SyncWorker retry count | **Hard-coded at 5, no public knob** | The framework guarantees obvious, safe defaults; apps that need different math wrap or replace `SyncWorker`. |
| `QueueItem::attempts` / `setAttempts()` | **Opt-in durable retry count, no-op default** | Lets a durable queue make `SyncWorker`'s retry budget survive a restart, while a queue with nowhere to persist the count need not implement anything. |
| `DeadLetterSink` | **Optional last constructor arg, replaces (not augments) the log line** | Gives a host a programmatic hand-off for a poisoned item; a throwing sink is caught and logged, the item is still removed — consistent with the framework's swallow-and-continue policy. |
| Two shipped durable queues, split by dependency | **`FileOfflineQueue` in the default target; `SqliteOfflineQueue` opt-in** | A host that cannot add a SQLite dependency still gets restart-durability for free; a host that wants indexed dedup and can accept the dependency opts in via `MORPH_BUILD_OFFLINE_SQLITE`. |
| Idempotency-key dedup strengthened in the durable queues, not the interface | **Partial unique index on non-empty `idempotency_key` (SQLite); linear scan over pending items (file)** | The base `IOfflineQueue` contract only stores the key; both durable reference implementations additionally enforce enqueue-time dedup as a deliberate strengthening, not a contract change, with identical semantics (see [`idempotencyKey`: deduping against the journal](#idempotencykey-deduping-against-the-journal)). `InMemoryOfflineQueue` does not dedup. |
| SyncWorker thread safety | **One owner; `run()` posts to it** | Two callers never overlap and neither blocks; the coordinator's `replay` step, already on the owner, drains inline. |
| Reconnect retry loop | **One task on an offline strand over an executor the host gives it** | The host owns the executor; the coordinator is pure orchestration with no hidden threads, and posting its own sequences keeps them off the I/O loop that calls it. |
| Reconnect step ordering | **Explicit in the `onOnline()` body** | The strict order (reconnect → activate → bind → replay) is the class's reason to exist — callers should never have to get it right themselves. |
| `onOnline()` / `onOffline()` serialised | **Same strand** | Prevents a race where a concurrent `onOffline()` replays into a local backend during an in-progress `onOnline()`. |
| `shouldContinue` re-checked before replay | **Second poll after bind** | The backend may have gone away during `activatePrimary()` / `bindContext()` — never replay into a backend that just became unreachable. |
| No sleep after final attempt | **`retryDelay` skipped on last iteration** | Wasting 2s after we already know we're giving up serves no purpose. |
| Conflict resolution lives in the model | **`SyncWorker` has no conflict hook; models reconcile in `onBackendChanged()`** | The framework cannot know whether a payload was superseded — only the domain model can. Keeping `SyncWorker`'s contract a delivery outcome (`bool`, or `ReplayOutcome`) avoids baking a conflict model into the framework; hosts that need merge/discard drain the queue inside `onBackendChanged()` instead (see [Conflict resolution on replay](#conflict-resolution-on-replay)). |

## Lifetime annotations

`SyncWorker`'s `IOfflineQueue& queue` and `exec::IExecutor& owner`, and
`ReconnectCoordinator`'s `exec::IExecutor& executor`, are marked
`MORPH_LIFETIMEBOUND` (`morph/attributes.hpp`) — the queue must outlive the
worker draining it, and each executor the object that posts to it.

The callbacks are annotated too: `NetworkMonitor`'s `probe`/`onOffline`/`onOnline`
and `SyncWorker`'s `replay`/`deadLetterSink`. Those are taken *by value*, so the
`std::function` itself is owned rather than borrowed; what the annotation
documents is that anything the stored callable refers to must outlive the object,
which matters here precisely because the callable runs on the I/O loop (or on
the worker's owner) for that object's whole life. See [concurrency_and_lifetimes.md](../concurrency_and_lifetimes.md#morph_lifetimebound--the-must-outlive-rules-told-to-the-compiler).

## Cross-references

- **[bridge.md](../core/bridge.md)** — `Bridge::switchBackend` is the mechanism the coordinator's
  `activatePrimary`/`activateLocal` dependencies drive (re-registers live
  handlers on the new backend, fires `onBackendChanged`). ARCHITECTURE.md's
  minimal wiring posts `switchBackend` from the monitor callback to the bridge's owner; see
  [Reconciling with ARCHITECTURE.md's direct wiring](#reconciling-with-architecturemds-direct-wiring).
  `onBackendChanged` on the freshly-reconstructed model is also the seam for the
  model-driven replay path in [Conflict resolution on replay](#conflict-resolution-on-replay)
  — a model can `drain()` the shared `IOfflineQueue` there and reconcile each
  item, instead of (not in addition to) using `SyncWorker`.
- **[journal.md](../journal/journal.md)** — the action log is a permanent, append-only audit/replay
  trail; `IOfflineQueue` is transient (holds pending writes, deletes them on
  delivery). The two are distinct: the journal's ordering is authoritative and
  entries already in a sink are never removed by the framework (append-only),
  though a durable sink that throws during `checkpoint()` can permanently lose
  that batch (watermark-advances-first — see journal.md's failure modes). Offline
  replay ordering only holds when every item succeeds (see
  [Failure modes](#failure-modes)). Do not conflate the offline queue's replay
  with journal replay.
- **`file_action_log.hpp`** — `FileOfflineQueue`'s torn-trailing-line tolerance
  and fsync-per-write durability directly mirror `FileActionLog`'s (see
  `docs/spec/journal/journal.md`); the two differ in that `FileOfflineQueue`
  also tombstones and reuses no id, since (unlike the append-only action log)
  its rows are removed and its retry counts are mutated in place.
- **[concurrency_and_lifetimes.md](../concurrency_and_lifetimes.md)** — the framework-wide rule that notification
  callbacks marshal work off the raising thread (the reason
  [NetworkMonitor callbacks must only post](#networkmonitor-callback-constraint)),
  plus the monitor's teardown/`stop()`-from-callback contract.
- **[error_handling.md](../error_handling.md)** — how a failed `execute()` surfaces to the application
  (the signal that drives [enqueue-on-failure](#ownership-who-enqueues)), and
  the framework's swallow-and-treat-as-failure policy that this file mirrors in
  `safeProbe`, `SyncWorker`'s replay `try/catch`, `SyncWorker`'s
  `DeadLetterSink` `try/catch`, and the coordinator's
  `callTryReconnect`/`callShouldContinue`.
- **[observability.md](../core/observability.md)** — `SyncWorker::run()`'s `queueDepth` gauge and
  `ReconnectCoordinator::onOnline()`'s `reconnectAttempts`/`reconnectOutcome`
  counters, fed through the same injectable `morph::observe` seam
  `RemoteServer`/`LocalBackend` use.
- **[testing_strategy.md](../testing_strategy.md)** — the soak test (`tests/soak/test_soak_reconnect_churn.cpp`)
  that drives this exact `NetworkMonitor` → `ReconnectCoordinator` → `SyncWorker`
  pipeline through hundreds of offline/online flaps and asserts the queue
  always fully drains and every reconnect attempt succeeds.
