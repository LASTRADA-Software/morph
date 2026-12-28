# Procedures — one operation over several models

A **procedure** is a server-side coroutine that a client calls like any action
and that works on several model instances as one operation: posting an invoice
updates the invoice and records a ledger entry. It receives the live instances
it works on from a context; the framework holds what keeps other actions off
them until it ends; and the procedure is validated, authorized, journaled and
announced once, as one action.

The name is *procedure*, not *service*: `ServerConfig::services` already names
the envelope extensions a server answers (`IEnvelopeService`).

Header: `include/morph/core/procedure.hpp`. The backends' side of it is
`include/morph/core/detail/procedure_host.hpp`.

## Contents

- [The problem](#the-problem)
- [What a procedure gives up](#what-a-procedure-gives-up)
- [API surface](#api-surface)
- [How a client calls a procedure](#how-a-client-calls-a-procedure)
- [What `acquire` gives](#what-acquire-gives)
- [Stateless and unkeyed models](#stateless-and-unkeyed-models)
- [Gates and their order](#gates-and-their-order)
- [Keys learned during the procedure](#keys-learned-during-the-procedure)
- [Conflicts and the framework's retry](#conflicts-and-the-frameworks-retry)
- [Calls](#calls)
- [The commit point and failure halfway](#the-commit-point-and-failure-halfway)
- [Cancellation, deadlines and shutdown](#cancellation-deadlines-and-shutdown)
- [Authorization](#authorization)
- [Journal](#journal)
- [Effects](#effects)
- [States and interleavings](#states-and-interleavings)
- [Lifetime](#lifetime)
- [Limits](#limits)
- [Key scope](#key-scope)
- [Closed sets](#closed-sets)
- [Local and remote](#local-and-remote)
- [Platform](#platform)
- [Decode and round-trip](#decode-and-round-trip)
- [Accessibility](#accessibility)
- [The two lims postings against this design](#the-two-lims-postings-against-this-design)
- [Decisions](#decisions)
- [Tests](#tests)
- [Out of scope](#out-of-scope)
- [Cross-references](#cross-references)

## The problem

An action runs on one model instance. An operation that changes two models has
two ways to run without procedures, and each loses something:

| Way | What is lost |
|---|---|
| Dispatch the second model's action from the first | It commits alone. A failure in between leaves one half committed until a retry converges. |
| Write both halves in the first model's transaction | The second half is not journaled or authorized as an operation, and its watchers hear it only if the composing code adds the effect with `BRIDGE_ADD_EFFECTS`. |

A procedure is the third way: the composing code runs one transaction of its own
over the models it names, and the framework treats the whole as one action.

## What a procedure gives up

Validation, authorization and journaling happen **once, for the procedure**. The
procedure's own validator and guard are the only checks; the journal holds one
entry, for the procedure; the changes of every model it touched are declared on
the procedure. Consequently:

- **No step keeps its own guard.** A rule a model's action enforces never runs
  when a procedure calls the model's functions. In `lims` that is
  `RecordPosting`'s rule (the `service` role at the company): a posting procedure
  must enforce it in its own guard or body.
- **No step keeps its own journal entry.** The journal holds no `RecordPosting`
  entry for a posting done by a procedure; it holds the procedure's entry, which
  names the instances the procedure touched.
- This drops part of what the `lims` records for invoice posting and goods
  receipt asked for ("two models' actions committed as one fact, each keeping
  its authorization, effects and journal"). Each keeps its effects; the
  authorization and journal are the procedure's. Those records say so when the
  postings move to procedures.

## API surface

```cpp
namespace morph::procedure {

inline constexpr std::size_t kMaxAcquired = 16;
inline constexpr std::chrono::milliseconds kDefaultAcquireTimeout{5000};
inline constexpr std::chrono::milliseconds kMaxAcquireTimeout{60000};
inline constexpr int kConflictAttempts = 3;
inline constexpr std::chrono::milliseconds kConflictBackoffMin{5};
inline constexpr std::chrono::milliseconds kConflictBackoffMax{50};

/// What a backend lets its procedures do.
struct ProcedureOptions {
    std::chrono::milliseconds acquireTimeout = kDefaultAcquireTimeout;
    void validate() const;  // std::invalid_argument outside (0, kMaxAcquireTimeout]
};

enum class Phase : std::uint8_t { Preparing, Committing, Committed };

struct Temporary {};
inline constexpr Temporary temporary{};

/// The key `acquire` takes for M: Temporary for a stateless M, its primary key otherwise.
template <typename M> using AcquireKey = /* … */;

/// The live model instances a procedure works on, and its commit point.
class ProcedureContext {
public:
    template <typename... Models>  // from one to kMaxAcquired
    core::async::Task<AcquiredHandles<Models...>> acquire(AcquireKey<Models>... keys);

    template <std::invocable Commit>
    void commit(Commit&& commit);

    [[nodiscard]] Phase phase() const noexcept;
    [[nodiscard]] std::string_view id() const noexcept;  // the procedure's action id
};

/// One acquired instance.
template <typename Model>
class Acquired {
public:
    template <typename Fn, typename... Args>
    core::async::Task<std::invoke_result_t<Fn, Model&, Args...>> call(Fn fn, Args... args);

    [[nodiscard]] std::optional<std::string> primary() const;  // empty for a temporary
};

/// What `acquire` returns: a plain struct with one public member per model, in order.
/// Specialised for each number of models up to kMaxAcquired; for two:
template <typename M0, typename M1>
struct AcquiredHandles<M0, M1> { Acquired<M0> h0; Acquired<M1> h1; };

/// What `onProcedureIncomplete` is told.
struct Incomplete {
    std::string procedure;  // the procedure's action id
    Phase phase;            // Committing or Committed
    std::string cause;      // what() of the throw
};

struct ProcedureBusyError;      // the acquire timeout ended a gate wait
struct ProcedureConflictError;  // a gate below a held one was not free
struct ProcedureLimitError;     // kMaxAcquired, or the server's maxLiveModels
struct ProcedureApplyError;     // a throw after the commit point; cause() is its text

/// The framework model every procedure is an action of. Type id "morph.Procedures".
struct Procedures;

}  // namespace morph::procedure

// Registers `fn` as the procedure for `Action`, under `id`. `fn` is
// `core::async::Task<R>(Action const&, ProcedureContext&)`.
BRIDGE_REGISTER_PROCEDURE(Action, fn, "Id")
```

A procedure, sketched for `lims` (the model functions it calls are illustrative):

```cpp
core::async::Task<InvoiceView> postInvoice(PostInvoice const& action, ProcedureContext& ctx) {
    auto [invoices, ledger] = co_await ctx.acquire<InvoiceModel, LedgerModel>(temporary, temporary);

    Lightweight::DataMapper mapper;                         // the application's transaction
    auto request = co_await invoices.call(&InvoiceModel::postingRequestIn, std::ref(mapper), action);
    auto entry = co_await ledger.call(&recordPostingIn, std::ref(mapper), request);
    ctx.commit([&] { mapper.commit(); });
    co_return co_await invoices.call(&InvoiceModel::postedView, action.invoice, entry.id);
}
BRIDGE_REGISTER_PROCEDURE(lims::PostInvoice, postInvoice, "PostInvoice")
BRIDGE_REGISTER_EFFECTS(lims::PostInvoice, ::morph::effects::updates<lims::InvoiceView>,
                        ::morph::effects::changes<lims::JournalEntryView>)
```

Rules:

- **A procedure is a coroutine.** `fn` must return `core::async::Task<R>`; a
  synchronous function is refused at compile time, because acquiring waits.
- **`AcquiredHandles` must be a plain struct, never tuple-like**: not a
  `std::tuple`, and with no `std::tuple_size` of its own. In
  `auto [a, b] = co_await ctx.acquire<A, B>(…)`, when `acquire` throws, the code
  gcc 15 makes for a tuple-like type destroys a value that was never made, and
  the process crashes instead of the caller getting the error. A plain struct is
  unpacked by its members, which gcc 15 compiles correctly, as other compilers
  do for both. So `std::get` and `std::apply` do not take it.
- **One `acquire` names from one to `kMaxAcquired` models**, and any other number
  is refused at compile time, also when keys repeat. The limit on instances is
  checked when it runs ([Limits](#limits)).
- **`Action` and `R` are ordinary action types.** They meet every requirement
  `BRIDGE_REGISTER_ACTION` places on an action and a result: a validator, a
  guard, records in the result, effects, a schema.
- **The registration is process-wide and happens at static initialisation**, as
  every action registration does: `BRIDGE_REGISTER_PROCEDURE` registers `Action`
  as an action of `Procedures` under `id`, and records `id` as a procedure's,
  which decides the effects it may declare ([Effects](#effects)). Under
  `MORPH_CLIENT_ONLY` it registers the action's id and schema only, as
  `BRIDGE_REGISTER_ACTION_FOR_CLIENT` does, and `fn` need only be declared. A
  client that has no `fn` to name uses
  `BRIDGE_REGISTER_PROCEDURE_FOR_CLIENT(Action, R, id)`, which names the result
  type instead, as `BRIDGE_REGISTER_ACTION_FOR_CLIENT` does.
- **The procedure is the only path to `fn`.** `Procedures` runs `fn` with a fresh
  context for each attempt ([Conflicts](#conflicts-and-the-frameworks-retry)); no
  other caller can hand `fn` a context.

## How a client calls a procedure

A procedure is an action of the framework model `morph::procedure::Procedures`,
which keeps no state, and a client calls it through an ordinary handler on that
type, over the `execute` envelope:

```cpp
BridgeHandler<morph::procedure::Procedures> procedures{bridge, gui};
procedures.execute(PostInvoice{.invoice = id}).then([](InvoiceView const& posted) { /* … */ });
```

What this gives without new machinery: the `execute` envelope and its 8 MiB
cap, admission, `LimitPolicy` (`maxInFlightExecutes`, `executeTimeout`),
`cancel`, execute deadlines, the payload schema, the offline queue, the
journal's recording site and fan-out. A screen's form submits to a procedure as
to any action.

- **An authorizer that decides by model type must admit `morph.Procedures`**
  for a caller to reach any procedure; it decides which procedures by action id.
- **One handler's procedures run one after another.** Each handler of
  `Procedures` binds one private host instance, whose action gate serialises
  the procedures sent through it, as for any model's actions. Two handlers, on
  one client or on two, run their procedures concurrently.

Where this document says "the procedure's action", it means the action of
`Procedures` that runs the procedure; "the host" is the private `Procedures`
instance that runs it, and "the procedure's strand" is the host's strand.

## What `acquire` gives

`acquire<M...>(keys...)` returns one `Acquired<M>` per argument, in the order of
the arguments. What it holds depends on the model, and the set is closed:

| The model | `acquire` gives | Gate held |
|---|---|---|
| Keyed (`KeyedModel<M>`) and not stateless | **The live shared instance** for the key: the one every shared handler naming that key reaches. If no instance holds the key, the context creates it in the backend's directory, as a shared `attach` would, and holds a reference to it. | Yes, until the procedure ends |
| Stateless (`morph::model::ModelFacts<M>::stateless`), keyed or not | **A temporary instance**, created for this procedure and destroyed when it ends. | No |
| Neither keyed nor stateless | Refused at compile time | — |
| `Procedures` itself | Refused at compile time | — |

**Why live instances.** A client that refetches after the procedure's change
event reads the new state from the instance it already uses; a fresh copy would
change the database and leave every live instance stale.

**Why an unkeyed stateful model is refused.** Every handler of such a model has a
private instance of its own, so there is no single "actual" instance for the
procedure to change; whichever it picked, the others would be stale.

**An instance the context creates** is constructed empty, as `attach` constructs
one: on `LocalBackend` by `ModelFactory::create<M>`, with the default action log
attached under its key; on `RemoteServer` by the server's registry, which tells
the model its key (`attachIdentity`). The procedure's first call is what loads
it. The procedure counts as the instance's first action for the directory's
hydration tracking ([shared_instances.md, "Failure
modes"](shared_instances.md#failure-modes)): when the procedure ends, the
instance is settled healthy on success and poisoned on failure, so a failed
procedure's instance is never handed to the next attacher.

**An empty key is refused.** `acquire` with a key whose text is empty throws
`std::invalid_argument` before it takes anything, as every attach path refuses
it: an empty key names no shareable instance. A key whose text is not one the
model's primary key type reads back unchanged is refused as an `attach` naming
it is ([shared_instances.md](shared_instances.md)).

**One `acquire` at a time.** A second `acquire` started on the same context
while one is still running throws `std::logic_error`: the gate order is planned
from the gates held when an `acquire` starts, and a failed one gives back every
lease it took.

**The stateless fact is core's.** `morph::model::ModelFacts<M>::stateless`
(`include/morph/core/model_facts.hpp`) is the one declaration. The UI catalog's
`morph::ui::author::ModelFacts<M>::stateless` defaults to it, so a model that
specialises the core fact is stateless to both; a specialisation of the UI fact
alone is seen by the catalog only.

## Stateless and unkeyed models

Most `lims` models are stateless and unkeyed, and there is no shared gate to
hold for them. A procedure still makes the operation over them consistent.

**There is nothing in memory to keep consistent.** A stateless model's state is
its store: `InvoiceModel`, `LedgerModel` and `ProcurementModel` each open a
mapper per call and keep nothing between calls. Two instances of such a model
are equivalent, so another action on another instance of the same model sees
exactly what this one would. Holding a gate would serialise nothing that
matters: a gate orders work on one instance, and the other actions run on other
instances.

**The consistency is the store's, and the procedure owns it.** The procedure
opens one transaction, passes it to every model's call, and commits once. What
another action observes between the procedure's steps is decided by the store's
isolation (SQLite: the write lock the first write takes; a server database: its
isolation level and the conditional updates the models already use), not by
morph. morph provides:

- one place that runs the transaction over both models, with one guard, one
  journal entry and the declared changes of both;
- the commit point, so a failure before it is reported as nothing having
  happened, and a failure after it is not;
- the same code on `LocalBackend` and `RemoteServer`.

morph does **not** provide isolation between a procedure and a concurrent action
on another instance of a stateless model. A rule that must hold against a
concurrent writer is the store's: a conditional update, a unique index, a lock
the transaction takes. Both `lims` postings already rely on exactly these
(an invoice moves to posted by a conditional update on the state it read, and the
ledger's transaction takes the write lock first).

A temporary has no key and no gate, is never entered in the directory, and is
reachable only through its `Acquired<M>`. Its calls run inline on the
procedure's strand, because nothing else can reach the temporary and a strand
of its own would add a hop and order nothing.

## Gates and their order

For each keyed, stateful instance, `acquire` takes the instance's **action
gate** ([coroutines.md, "Not re-entrant: the action
gate"](coroutines.md#not-re-entrant-the-action-gate)) as a **lease**: the gate
is held, by the procedure, until the procedure ends.

- **Entering.** The context posts to the instance's strand and enters the gate
  as an action does: at once if it is free, otherwise queued in arrival order
  behind the actions already queued. An action already running, a Task handler
  suspended included, finishes first.
- **While held.** Every action for the instance, reads included, must queue
  behind the lease. Only the procedure's own calls run on the instance, so no
  other action ever observes the instance between two of the procedure's calls.
- **Order.** The **gate key** is `(modelTypeId, keyToString(primary))`, compared
  as byte strings, first by type id, then by key. Within one `acquire`, gates
  are always taken one at a time in ascending gate-key order, whatever order the
  arguments name them in.
- **Duplicates.** The same `(model, key)` named twice in one procedure, in one
  `acquire` or in two, is one lease: the second gets a handle to the same
  instance and takes nothing.
- **Bounded wait.** Every wait for a gate is bounded by the acquire timeout
  ([Limits](#limits)) and by the procedure's stop token. A wait that ends either
  way leaves the gate's queue — its queued entry, when its turn comes, leaves
  the gate at once without running — and fails `acquire` with
  `ProcedureBusyError` on the timeout and `core::async::OperationCancelled` on
  a stop. The procedure then ends as any throw in `Preparing` ends it, which
  releases every lease it holds. An instance the stopped `acquire` had created
  is settled as failed before its reference is released, so no attacher is
  handed an instance nobody hydrated.

**Two procedures never wait for each other in a cycle.** A procedure waits only
for a gate whose key is above every gate it holds
([Keys learned during the procedure](#keys-learned-during-the-procedure)), so
no cycle of waits can form among procedures.

**What the order does not cover.** An ordinary Task handler holds its instance's
gate while it awaits another model's action, and it waits in no order. A
procedure holding `A` and waiting for `B`, while a Task handler on `B` awaits an
action on `A`, wait for each other. The acquire timeout ends that wait: the
procedure fails with `ProcedureBusyError`, releases `A`, and the handler's
action runs.

**Self-deadlock.** A Task handler on instance `A` that awaits a procedure
acquiring `A` waits for itself, as a Task handler that awaits an action on its
own model does ([coroutines.md](coroutines.md)). The framework does not detect
it: detecting it needs the gates a call's caller holds to travel with the call,
across the wire when the call goes through an internal client, and nothing
carries that. The acquire timeout ends it with `ProcedureBusyError`.

## Keys learned during the procedure

A procedure may read a key from one model (an invoice's company, say) and then
lock the model with that key. A key learned later may sort below a gate already
held. The rule is **ordered, else try**:

- `acquire` may be called more than once in `Preparing`.
- A gate whose key sorts **above every gate already held** is waited for, up to
  the acquire timeout.
- A gate whose key sorts **below a gate already held** is never waited for: it
  is taken only if it is free at that moment, and otherwise `acquire` throws
  `ProcedureConflictError` at once.
- `acquire` after the commit point is refused with `std::logic_error`: a
  conflict there would fail a procedure whose writes may be durable.

**Declare-then-acquire is the normal form.** When every key is in the payload,
one `acquire` names them all and no conflict is possible. A conflict arises
only for a key learned from a model already held, and only under contention.

In both `lims` postings every model is stateless, so no gate is taken and the
question does not arise; this rule is for keyed, stateful models.

## Conflicts and the framework's retry

A conflict always happens before the commit point, because `acquire` is refused
from the commit point on. The framework therefore retries it:

- **A `ProcedureConflictError` that ends the procedure in `Preparing` is
  retried** by the framework, up to `kConflictAttempts` (3) attempts in total.
- **Each attempt is a fresh run.** Every lease, directory reference and
  temporary of the failed attempt is released first; `fn` is then called again
  with a new context and the same decoded action.
- **Between attempts the framework waits** a random backoff, uniform in
  [`kConflictBackoffMin`, `kConflictBackoffMax`] = [5, 50] ms, so two
  procedures that collided do not collide again in lockstep. The wait is
  stop-aware: a stop during it ends the procedure with `OperationCancelled`.
- **After the last attempt** the caller receives the `ProcedureConflictError`.
- **No other error is retried**, and nothing is retried once the commit point
  has been reached: a `ProcedureConflictError` the author throws after `commit`
  is reported as any throw in that phase is.
- **The guard and the validator run once**, before the first attempt, and the
  journal holds one entry for the call, describing the last attempt.

## Calls

`Acquired<M>::call(fn, args...)` runs `std::invoke(fn, model, args...)`:

- **Where.** For a shared instance, on the instance's strand, as a posted task
  that does not enter the gate: the procedure's lease holds it. For a
  temporary, inline on the procedure's strand.
- **Under what.** The procedure's session (`session::current()`, the verified
  principal) and its `RunOrigin` are installed around a call on a shared
  instance; a call on a temporary runs on the procedure's strand, where they
  are installed already. A model that checks a principal itself sees the
  procedure's caller.
- **What it is not.** A call is a plain function call. It runs no validator, no
  guard, no journal entry and no effects, even when `fn` is the model's own
  `execute` overload for an action.
- **One at a time per handle.** A second `call` on a handle whose previous call
  has not settled throws `std::logic_error` before posting anything. Calls on
  different handles may overlap.
- **Synchronous functions only.** `fn` must not return a `core::async::Task`;
  one that does is refused at compile time. The strands' around-task hook
  restores a session on a resumption only for an instance's running Task
  handler, and a call is not one; a suspended call would also free the strand
  for nothing, since the lease keeps every action out anyway.
- **A throw** from `fn` reaches the procedure at its `co_await`, as the
  exception `fn` threw. The lease is still held.
- **A call after the procedure ended** (a handle copied into a detached task)
  throws `std::logic_error`. Handles share the context's control block, so the
  check never reads freed memory.
- **A call while `commit`'s function runs** is impossible: `commit` is
  synchronous, so nothing else of the procedure runs meanwhile.

## The commit point and failure halfway

morph takes no snapshot and rolls nothing back: not the store, which is the
application's, and not model memory, which morph cannot copy. The rule for
authors is **write, commit, then apply to memory**, and the context's
`commit(fn)` marks where the writes may have become durable. `commit` is
synchronous: it sets the phase to `Committing`, calls `fn` on the procedure's
strand, and sets the phase to `Committed` when `fn` returns. The phase is one
of three:

| Phase | From | To |
|---|---|---|
| `Preparing` | The procedure starts | `commit` is called |
| `Committing` | `commit` calls `fn` | `fn` returns or throws |
| `Committed` | `fn` returns | The procedure ends |

`commit` may be called once; a second call, or a call after the procedure
ended, throws `std::logic_error` without calling `fn`. A procedure that never
calls `commit` stays in `Preparing` until it ends, and its success is its
commit point. That suits a procedure that writes nothing, or whose writes are
each durable on their own and whose author accepts that a failure between them
is a partial write.

What a throw leaves, by phase:

| A throw in | The store | Model memory | The caller is told | Journal | Changes sent |
|---|---|---|---|---|---|
| `Preparing` | Unchanged, when the procedure's transaction rolls back on destruction (the author's RAII; morph cannot check it) | Unchanged, when the procedure has applied nothing yet (the rule above; morph cannot check it) | The exception, as a throw from an action is | `Failed`, its `what()` | None |
| `Committing` (`fn` threw) | **Unknown**: a commit can fail after the store made it durable (a lost connection) | Unchanged, by the rule | The exception | `Failed`, its `what()`, with `commit: "unknown"` | The declared changes, as whole types |
| `Committed` (applying threw) | Changed | **Partly applied**: what the calls before the throw applied stays applied; morph reverts nothing | `ProcedureApplyError`: `what()` is `"procedure committed but did not finish: <cause>"`, `cause()` the throw's text | `Succeeded`, `result` empty, `error` the cause, `commit: "committed"` | The declared changes, as whole types |

A procedure whose writes may be durable is never reported as a plain failure,
for the reason [post_commit_tail.md](post_commit_tail.md) gives for an action: a
caller told "failed" retries, and applies the write twice. `ProcedureApplyError`
is a `std::runtime_error`, so generic handling still works, and is distinct
from the procedure's own exceptions, as `ActionRecordingError` is. The changes
are sent as whole types because an `updates<R>` effect needs the result's rows
and there is no result; a spurious refetch costs a fetch, a missed one leaves a
screen wrong.

**Reloading what was not applied.** After a throw in `Committing` or
`Committed`, the instances the procedure holds may disagree with the store. A
model may declare

```cpp
void onProcedureIncomplete(morph::procedure::Incomplete const& what);
```

detected structurally, as `onBackendChanged` is. The framework calls it on every
acquired shared instance whose model declares it, on the instance's strand,
inside the still-held lease, before any lease is released, so no action sees
the instance between the failure and the reload. A throw from the hook is
logged and the next instance's hook still runs. Temporaries are not told: a
temporary is destroyed when the procedure ends and reloads nothing anyone
reads. A model without the hook is left as the calls left it: it shows stale
or half-applied state until it next loads.

## Cancellation, deadlines and shutdown

A procedure is a Task handler of its action, so every verb that stops a Task
handler stops it ([concurrency_and_lifetimes.md,
"Cancellation"](../concurrency_and_lifetimes.md#cancellation--what-a-cancel-verb-stops)):
`LimitPolicy::executeTimeout`, a client's execute deadline or `cancel`, a
stopped `CallbackScope`, `switchBackend`, `~Bridge`, and a backend's teardown.
What a stop does depends on the phase:

- **`Preparing`.** `acquire` and `call` check the stop token before they start
  anything and throw `OperationCancelled` once a stop is requested. A gate wait
  in progress leaves the queue and throws `OperationCancelled`. A call already
  posted to a strand is synchronous and finishes; its `co_await` delivers its
  result, and the stop is observed by the next `acquire` or `call`. The
  procedure unwinds with the phase table's `Preparing` row.
- **`Committing`.** `fn` is synchronous and is never interrupted.
- **`Committed`.** Stops are **deferred**: from the commit point on, `call` does
  not observe the stop token, so the procedure finishes applying what it
  committed. Its caller may already have been answered (a deadline's
  `ClientTimeoutError`, a server's `err "timeout"`); the procedure's outcome is
  then journaled and announced as usual and reaches no caller, as a late result
  never does. A result that cannot be moved into the waiting `call` reaches the
  procedure as that failure. Awaitables the author uses besides `call` observe the stop as they
  always do.

`RemoteServer::beginShutdown` refuses new executes, so new procedures, and lets
running ones finish; `drainedWithin` counts them as executes. A backend's
teardown stops a running procedure as above; where the strands are sealed, the
unwinding releases its leases inline. A procedure that acquires a keyed
instance after its backend was destroyed fails with `OperationCancelled`; on a
`LocalBackend` that is not installed in a `Bridge` yet, with `std::logic_error`.
After `RemoteServer::stopTimers()` a wait for a gate or between two attempts has
no timer, and ends only by its gate or its stop.

## Authorization

The procedure's action is admitted exactly as any action is, and that is the
only authorization a procedure has:

1. `IAuthorizer::admit(ctx, "morph.Procedures", procedureId)`: by type and action.
2. `authorizeInstance` for the caller's own host instance, as for any execute.
3. The validator, then the guard of the procedure's action, on the decoded
   payload ([action_guards.md](action_guards.md)). Only the payload form,
   `check(Action const&)`, is allowed; the model form is refused at compile
   time, because the host holds nothing a rule could read. A rule that needs an
   acquired instance's state is judged in the procedure, after `acquire`, as a
   rule that must hold atomically with the write is judged in `execute`.

**`acquire` consults no authorizer hook.** Neither `authorizeInstance` for an
acquired instance nor `authorizeRegister` for an instance the context creates:
the procedure is server code acting on behalf of an operation already
authorized, and its guard is the only check. A rule a model's own action
enforces (`RecordPosting`'s `service` role at the company) never runs; the
procedure's guard must state it. A procedure that reaches an instance its
caller could not have reached through `execute` is the procedure author's
decision, made in the guard.

A guard refusal is journaled `Failed` and reaches `onGuardRefused` of the host,
which declares none; `fn` never runs, so nothing is acquired.

## Journal

One `LogEntry` per procedure call — not per attempt — recorded on the host's
action log by the same execution site, and with the same rules, as any Task
handler's ([journal.md, "LogEntry"](../journal/journal.md#logentry--one-recorded-action-execution)):

| Field | Value |
|---|---|
| `modelType` | `morph.Procedures` |
| `entityKey` | The host's, which is empty |
| `actionType` | The procedure's id |
| `payload`, `schema`, `principal`, `timestampMs`, `originKind`, `originText` | As for any action |
| `result` | The result, on success; empty otherwise |
| `outcome`, `error` | By the phase table |
| `touched` | The instances the last attempt acquired, in the order the procedure first named them (argument order, not gate order): `"<modelType>/<primary>"` for a shared instance, `"<modelType>"` for a temporary. Empty for an ordinary action, and for a procedure refused before `fn` ran. |
| `commit` | Empty for an ordinary action and for a procedure that succeeded or threw in `Preparing`; `"unknown"` for a throw in `Committing`; `"committed"` for a throw in `Committed` |

`touched` and `commit` are optional, defaulted fields: a line without them reads
as empty, which needs no `kLogFormatVersion` bump ([journal.md, "Data-at-rest
contract"](../journal/journal.md#data-at-rest-contract)). The commit state is a
field rather than a third `Outcome` value because `Outcome` is a closed set an
older reader decodes.

**Replay.** A procedure entry is a fact about several instances and about the
store, and calls are not actions, so it cannot be re-dispatched onto one holder.

- `replay("morph.Procedures", …)` must throw `std::runtime_error` naming the
  type before it creates or dispatches anything: procedures are never
  replayable.
- A keyed model whose state a procedure changes (one a procedure declares
  `changesInstanceOf<M>` on) cannot be reconstructed from its own entries,
  which do not hold the procedure's changes. `replay(M, …)` must throw
  `std::runtime_error` for such a model, naming the procedure, rather than
  return a state that silently lacks the procedure's changes. Such a model is
  reconstructed from its store.
- `SessionLog::undoLast()` over a procedure entry refuses, as replay does.

## Effects

A procedure declares effects on its action with `BRIDGE_REGISTER_EFFECTS`, and
the composing code may add to them with `BRIDGE_ADD_EFFECTS`. Because the
procedure is composing code (it names both modules' models), it usually names
both modules' records directly, and no addition is needed.

| Effect | On a procedure |
|---|---|
| `updates<R>` | As for any action: the result's rows of `R` |
| `changes<R>` | As for any action |
| `none` | As for any action |
| `changesInstance` | **Refused** with `EffectsRegistrationError`: the instance the action ran on is the host, which holds nothing |
| `changesInstanceOf<M>` | Every instance of `M` the procedure acquired is reported changed, by `(modelType, primary)`, whether or not the procedure changed it |

`changesInstanceOf<M>` requires `M` to be a registered, keyed, stateful model; a
stateless or unkeyed `M` is refused with `EffectsRegistrationError`, since no
watcher watches such an instance. It may be declared on a procedure only, and
is refused on an ordinary action. It is declared, not computed, like every
effect: over-reporting costs a refetch, and a runtime mark could be forgotten. The
catalog a screen reads (`morph::ui::effectsInfo`) leaves it out: which
instances were acquired is known only to the server that ran the procedure,
which names them in its change event.

On success, the changes are derived from the declared effects, the result and
the acquired instances, and sent as an execute's are. On failure the phase
table says what is sent.

## States and interleavings

The fields that change what an operation means: the procedure's **phase**
(Acquiring is `Preparing` with a gate wait in progress), each instance's
**lease** (waiting, held, released), whether a handle has a **call in flight**,
and whether the procedure has **ended**.

| Operation \ state | Waiting for a gate | `Preparing`, leases held | `Committing` | `Committed` | Ended |
|---|---|---|---|---|---|
| An action on a held instance, from any client | — | Queues behind the lease | Queues | Queues | Runs |
| A second procedure acquiring a held instance | Queues in gate order | Queues (bounded), or conflicts if below a gate it holds | Queues | Queues | Runs |
| A stop (deadline, cancel, teardown) | Leaves the queue; `OperationCancelled`; leases released | Next `acquire` or `call` throws `OperationCancelled` | Not observed by `fn` | Deferred: the procedure finishes | Nothing |
| The acquire timeout | Leaves the queue; `ProcedureBusyError`; leases released | n/a | n/a | n/a | n/a |
| `acquire` of keys sorting above every held gate | — | Waits (bounded) | `std::logic_error` | `std::logic_error` | `std::logic_error` |
| `acquire` of a key sorting below a held gate | — | Takes it if free, else `ProcedureConflictError` | `std::logic_error` | `std::logic_error` | `std::logic_error` |
| `acquire` past `kMaxAcquired` | — | `ProcedureLimitError`, nothing of the call taken | `std::logic_error` | `std::logic_error` | `std::logic_error` |
| `call` | — | Runs | Impossible (`commit` is synchronous) | Runs, not stop-aware | `std::logic_error` |
| `call` on a handle whose call is in flight | — | `std::logic_error` | — | `std::logic_error` | `std::logic_error` |
| `commit` | — | Enters `Committing` | `std::logic_error` | `std::logic_error` | `std::logic_error` |
| The last other client of a held instance releases it | — | The procedure's reference keeps it alive; it is destroyed, with its reclaim action, when the procedure releases | Same | Same | — |
| The caller's connection closes | Procedure continues; reply dropped | Same | Same | Same | — |
| A client re-points its handler away from a held instance | Unaffected | Unaffected | Unaffected | Unaffected | — |
| A throw from a call | n/a | Phase table, `Preparing` | n/a | Phase table, `Committed` | n/a |

## Lifetime

- **`ProcedureContext`** is created by the framework for each attempt and lives
  until the attempt ends. The procedure receives it by reference; it must not
  keep it.
- **A handle** (`Acquired<M>`) shares the context's control block. It is valid
  for calls until the attempt ends; afterwards every call throws
  `std::logic_error`.
- **A lease** ends when the attempt ends, on every exit: return, throw, stop,
  teardown. An attempt whose coroutine frame is destroyed while suspended, so
  that it never ends, gives back what it holds when its state is destroyed:
  the gates, the directory references, and a created instance settled as
  failed. The order at the end of an attempt is: the reload hooks (after a
  throw at or after the commit point), the hydration settle of every instance
  the context created, the release of every lease, each on its instance's
  strand so the next queued action starts, the release of every directory
  reference the context took, and the destruction of the temporaries. The
  settle comes before the lease's release so that no action and no attacher
  meets a created instance whose outcome is known but not yet recorded. The journal entry,
  the derivation of changes and the reply follow, once the last attempt has
  ended, from the host's own execution site.
- **A context-created instance** holds one directory reference from the
  context, released at the end of the attempt. An `acquire` that fails part
  way (a limit, a timeout, a conflict, a stop) settles every instance it
  created as failed before it gives them back, so an attacher that reached one
  meanwhile keeps it, and the next attacher of that key gets a fresh instance,
  never one whose creator failed. If it is the last, the instance
  is destroyed as any release destroys it, and on `RemoteServer` its reclaim
  action runs first.
- **A temporary** is destroyed at the end of the attempt, on the procedure's
  strand. Its destructor is not an action and announces nothing.
- **The host instance** is the caller's handler's private instance, with that
  handler's lifetime.

## Limits

| Limit | Value | At the edge | One past |
|---|---|---|---|
| Instances per attempt (`kMaxAcquired`), shared and temporary together, duplicates counted once | 16, inclusive | The 16th is acquired | The `acquire` that would hold a 17th throws `ProcedureLimitError` before it takes any gate or directory reference of that call; leases already held stay held until the attempt ends |
| Acquire timeout (`ProcedureOptions::acquireTimeout`) | 5 s by default; set per backend (`LocalBackend::setProcedureOptions`, `ServerConfig::procedures`); valid range (0, 60 s], inclusive of 60 s | A gate granted before the timer fires is taken | `ProcedureBusyError`. A value of 0 or less, or above 60 s, is refused with `std::invalid_argument` when it is set |
| Attempts on a conflict | 3 in total | The third attempt runs | Its conflict reaches the caller |
| Backoff between attempts | Uniform in [5, 50] ms, both ends inclusive | — | — |
| Nesting depth | 0: a procedure never calls another through the framework | — | See below |
| Payload and result | The `execute` envelope's 8 MiB cap (`LimitPolicy`), as for any action | — | Refused as an oversized envelope is |
| Live instances | `LimitPolicy::maxLiveModels` counts a context-created shared instance as a `register` does, checked before construction | — | `acquire` throws `ProcedureLimitError` (`"too many models"`) before construction |
| Temporaries | Not counted by `maxLiveModels`: they are bounded by `kMaxAcquired` times `maxInFlightExecutes` | — | — |

**Nesting.** The context offers no way to call another procedure. A procedure
that needs another's work calls that procedure's function directly with its own
context: an `acquire` of an instance already held returns the held handle, so
the shared work runs inside the outer procedure's leases, under one journal
entry and one commit point. A procedure that dispatches another procedure
through an internal client starts a separate operation that is neither detected
nor refused; if it acquires a gate the first holds, it waits until the acquire
timeout and fails. Detecting a nested dispatch would need the caller's identity
to travel with the call, as self-deadlock detection would.

## Key scope

- **A procedure's id** is an action id of `morph.Procedures`, unique among
  procedures in the process. Two registrations of one id for different action
  types are refused at registration, as for any action. Two modules that choose
  the same id cannot both be linked into one server.
- **A gate key** `(modelTypeId, primary)` is unique within one backend's
  instance directory: one `RemoteServer`, or one `LocalBackend`. Two backends in
  one process have separate directories and separate gates, and a procedure on
  one locks nothing on the other. Two processes share nothing
  ([shared_instances.md, "The instance directory"](shared_instances.md#the-instance-directory)).
- **Two owners of one key.** A shared instance has no owner, so two principals'
  procedures naming one key acquire the same instance, one after the other.
  What each may do is its own procedure's guard.
- **A temporary** has no key, and is unique to one acquisition: two temporaries
  of one model in one attempt are two instances.

## Closed sets

- **What `acquire` accepts**: the four rows of [What `acquire`
  gives](#what-acquire-gives). An unkeyed stateful model, and `Procedures`
  itself, are compile errors.
- **Phases**: `Preparing`, `Committing`, `Committed`. A `switch` over `Phase`
  lists all three.
- **Effects on a procedure**: the five rows of [Effects](#effects); any other
  is refused when the registries are first read.
- **What a caller is told on failure**: the procedure's own exception,
  `OperationCancelled`, `ProcedureBusyError`, `ProcedureConflictError`,
  `ProcedureLimitError`, `ProcedureApplyError`, or `std::logic_error` for a
  misuse of the context. The `Procedure*` errors derive from
  `std::runtime_error`.
- **What `call` runs**: a callable invocable with `M&` and the arguments,
  returning a non-Task value or `void`.
- **What is retried**: `ProcedureConflictError` in `Preparing`, nothing else.

## Local and remote

The procedure runs where model actions run: in `LocalBackend` in process, or in
`RemoteServer`. The call site and the procedure's code are the same on both,
and every rule in this document holds on both.

| | `LocalBackend` | `RemoteServer` |
|---|---|---|
| Directory | The backend's, touched on the backend's owner: the context posts its directory work there, so a procedure on `LocalBackend` needs the backend installed in a `Bridge` (which names the owner) to acquire a keyed instance | The server's, touched on the server strand |
| Gates and strands | The backend's | The server's |
| Admission | `LocalBackend` installs the session; no authorizer | `admit`, `authorizeInstance` on the host |
| Changes | The caller's cache applies the declared records from the reply; the backend delivers the acquired instances as a `changes` event, and the declared records too when the procedure failed after its commit point began or could not be recorded | Fanned out to every watcher |
| A context-created instance's release | Destroyed where released; no reclaim action | Reclaim action, then destroyed |
| Options | `LocalBackend::setProcedureOptions` | `ServerConfig::procedures`, validated at construction |

A client-only build calls a procedure like any action; the server runs it. A
procedure never runs on a client and never acquires an instance on another
process.

**What a remote caller is told.** The procedure's exceptions are host
exceptions to `RemoteServer`, so a remote caller receives each of them —
`ProcedureBusyError`, `ProcedureConflictError`, `ProcedureLimitError`,
`ProcedureApplyError`, `OperationCancelled` and the author's own — as the
server's redacted internal error, with the reference the server logged the
cause under, exactly as for any action's exception
([backend.md](backend.md)). Only a `LocalBackend` caller catches the typed
exception. The journal entry and the change event are the same on both.

**What a server announces.** The changes are derived on the host's strand once
the procedure has ended, from the declared effects, the result, and the shared
instances the last attempt acquired; a `changesInstanceOf<M>` reports each
acquired instance of `M` by `(modelType, primary)`. After a failure in
`Committing` or `Committed` the declared effects are announced too, with every
`updates<R>` as a whole-type change of `R`, since there is no result to read
rows from. A failure in `Preparing` announces nothing. A temporary is never
announced.

## Platform

Nothing in a procedure depends on type widths, locale or path encoding: keys are
compared as the byte strings `keyToString` writes, so the gate order is the
same on every platform. The backoff draws from a per-thread generator; its
values are not part of any contract. On the single-threaded WebAssembly build a
`LocalBackend` procedure runs on the browser's loop: a gate wait is a queued
entry, the acquire timeout rides `TimeoutScheduler`'s host-driven loop, and a
teardown releases leases inline.

## Decode and round-trip

- **The payload** is decoded into a default-constructed action, as every
  action's is; a procedure has no state beside its payload, so there is no live
  object to decode into. Every attempt reads the same decoded action.
- **The journal entry** round-trips through `toJson`/`fromJson` with `touched`
  and `commit`; a line without them reads as empty, which is an ordinary
  action's entry. An older build reading a newer line drops both, and a
  load-then-save through it loses them: that is the data-at-rest contract for
  every additive field.
- **The context** has no wire form and is never persisted.

## Accessibility

Does not apply: a procedure has no surface of its own. A screen that runs one
runs it as a mutation of `Procedures`, with the same announcement and focus
behaviour as any mutation.

## The two lims postings against this design

**Invoice posting.** Both models are stateless, so `acquire` gives two
temporaries and takes no gate. The procedure runs the shared-transaction posting
`lims` already has: the ledger's entry through the caller's mapper, the number
and the posted state in the same transaction, one commit. Against the three
measured losses of the shared transaction:

- **The watching accountant is told**: `changes<JournalEntryView>` is declared on
  the procedure itself, where the procedure's translation unit names both
  records.
- **Authorization**: the procedure's guard states the posting rule. It must
  cover what `RecordPosting`'s rule covered (the `service` role at the company);
  the shared-transaction run, which skips that rule, is what the test of a
  principal with no role must refuse.
- **Journal**: one `PostInvoice` procedure entry naming `InvoiceModel` and
  `LedgerModel` in `touched`. There is no `RecordPosting` entry; that part of the
  requirement is dropped, as [What a procedure gives
  up](#what-a-procedure-gives-up) says.

A failure before the commit leaves nothing and spends no number, as the shared
transaction already measured. The retry machinery of the dispatched posting
(`FindPosting`, the source key converging) is no longer needed for posting.

**Goods receipt.** `ProcurementModel` and `LedgerModel` are stateless: the same
shape. The guard must state the ledger rule at the receipt's company, which
`lims` measured the shared transaction skipping for a principal holding the role
at another company only.

Neither posting exercises a gate. A keyed, stateful pair (a sample and its
reservation, say) is what the gate tests below use.

## Decisions

Each was open in the design's draft and is settled as follows; the sections
above state them as rules.

| # | Question | Decision |
|---|---|---|
| D1 | How a client calls a procedure | An action of the framework model `morph::procedure::Procedures`, over the `execute` envelope |
| D2 | Where the stateless fact lives | `morph::model::ModelFacts<M>::stateless`; the UI catalog's fact defaults to it |
| D3 | Self-deadlock (a Task handler on `A` awaiting a procedure that acquires `A`) | Documented; the acquire timeout ends it |
| D4 | Keys learned during the procedure | Ordered, else try (`ProcedureConflictError`); declare-then-acquire as the normal form; no `acquire` after the commit point |
| D5 | Task-returning model functions in `call` | Refused at compile time |
| D6 | What a throw at or after the commit point reports | `Committing`: `Failed` + `commit: "unknown"`; `Committed`: `ProcedureApplyError`, journaled `Succeeded` with the cause; both send the declared changes as whole types |
| D7 | Memory left behind after such a throw | A structural `onProcedureIncomplete` hook, called inside the lease |
| D8 | A stop after the commit point | Deferred; the procedure finishes applying |
| D9 | Journal fields | Additive `touched` and `commit`; no new `Outcome` value |
| D10 | Replay | `replay` refuses procedure entries, and any model a procedure declares `changesInstanceOf` on |
| D11 | Which acquired instances `changesInstanceOf<M>` reports | Every acquired instance of `M` |
| D12 | Acquire timeout | 5 s default, per backend, valid range (0, 60 s] |
| D13 | Nesting | No API for it; compose by calling the other procedure's function with the same context |
| — | Instances per call | 16, checked before any gate of that `acquire` is taken |
| — | Retry on a conflict | 3 attempts, 5–50 ms jittered backoff, done by the framework |
| — | One client's procedures | Run one after another per handler, as any model's actions do |

## Tests

Each names the rule it holds and the mutation it must be seen failing on.

| Rule | Test | Mutation it fails on |
|---|---|---|
| Within one `acquire`, gates are taken in ascending gate-key order | A procedure names `B` before `A` while a Task handler holds `A`: while the procedure waits for `A` it holds nothing, so an action on `B` runs | Gates taken in argument order |
| Two procedures naming the same two instances in opposite order both finish | Each runs concurrently from its own handler; both complete, on `LocalBackend` and over `RemoteServer`, each in exactly one attempt, so the order is proven without the retry | Gates taken in argument order (a try below a held gate conflicts, and the retry runs a second attempt) |
| No other action observes an instance between two calls | An action on a held instance is queued while the procedure is between calls; it reads the state after the procedure's last call | A call that enters the gate (the lease not honoured) |
| A watching connection is told | A connection watching two acquired instances receives one change event naming both after a success, none after a failure in `Preparing`, and one after a failure in `Committing`; a connection watching another key, and the caller, receive none | `changesInstanceOf` reporting nothing; announcing after `Preparing` |
| An injected commit failure leaves memory and store unchanged | `fn` throws before the store commits: the store's rows, each instance's state and the number series are as before; no change event; the next action on each instance runs | Leases not released on a throw |
| A throw in `Committed` is `ProcedureApplyError`, journaled `Succeeded`, and announced | The second apply call throws: the caller gets `ProcedureApplyError` with the cause; the entry has `commit: "committed"`; watchers are told; `onProcedureIncomplete` ran on the instance, inside the lease (an action queued behind it sees the reloaded state) | Reporting the plain exception; releasing before the hook |
| A throw in `Committing` is journaled `commit: "unknown"` and announced | `fn` throws after the store committed | Treating it as `Preparing` |
| Leases and temporaries are released on every exit | Return, throw, `executeTimeout` while waiting for a gate, `executeTimeout` between calls, `~Bridge`, `RemoteServer` teardown: afterwards an action on each instance runs, and after a teardown every account the procedure made is destroyed | Any exit path that skips the release |
| A stop after the commit point is deferred | A stop requested after `commit`: the remaining apply calls run; the entry is `Succeeded` | Stop-aware `call` after the commit |
| The acquire timeout ends a wait, including the Task-handler cycle | A Task handler on `A` holds it: the procedure fails `ProcedureBusyError` after the timeout, and the next action on `A` runs once the handler ends | An unbounded wait; an abandoned queue entry that runs |
| Ordered, else try | A later `acquire` above every held gate waits; one below a held gate takes a free gate, and fails `ProcedureConflictError` on a held one without waiting; `acquire` after `commit` throws `std::logic_error` | A below-order acquire that waits; an acquire after commit that runs |
| A conflict is retried 3 times with backoff | A persistent conflict runs `fn` exactly 3 times and reaches the caller; one that clears runs `fn` again and succeeds | No retry; retrying after the commit point |
| The same key twice is one lease | `acquire<A, A>(k, k)` and two `acquire` calls naming `k` give handles to one instance, and the gate is entered once | A second entry, which deadlocks on itself |
| The handles are unpacked where they are acquired | `auto [a, b] = co_await ctx.acquire<A, B>(…)` on an ended context throws `std::logic_error` to the caller, built with gcc 15 in Debug; for each number of models from 1 to 16 the result is an aggregate of the handles in order and not tuple-like; 0 and 17 models do not compile | Returning a `std::tuple`; a specialisation with members out of order |
| `kMaxAcquired` | 16 instances succeed; the 17th throws `ProcedureLimitError` and holds nothing of its call | The bound checked after taking gates |
| Acquire timeout range | 0 and 60001 ms are refused with `std::invalid_argument`; 1 ms and 60 s are accepted | Accepting 0 |
| An unkeyed stateful model is refused | A compile check | Admitting it |
| A stateless model gets a temporary and no gate | Two concurrent procedures over one stateless model are both inside their calls at the same instant | A gate on the temporary |
| A context-created instance is shared and released | A procedure acquiring a key no client holds creates it; a client attaching while the procedure holds it gets the same instance and sees the procedure's state; when an `acquire` that created an instance fails part way, the next attacher gets a fresh instance even though a client attached meanwhile | Creating outside the directory; a failed `acquire` that leaves its instance pending |
| `maxLiveModels` is checked before construction | At the cap, a procedure's `acquire` of a new key and a client's shared attach of a new key are both refused, and the model's constructor never ran | Checking only after construction |
| `acquire` consults no authorizer hook | An authorizer whose `authorizeInstance` refuses every instance but the host: the procedure still acquires and calls, and the hook was asked for the host only | Consulting the hook for acquired instances |
| The procedure's guard is the only check | A guard refusing, on `LocalBackend` and over `RemoteServer`: `fn` never runs; a model function a call runs performs no guard of its action | Running the step action's guard |
| One journal entry | One entry, `actionType` the procedure, `touched` in acquisition order; no entry of any model a call ran on | Recording calls |
| Replay refuses | `replay("morph.Procedures", …)` and `replay(M, …)` for a model a procedure declares `changesInstanceOf<M>` on both throw; `SessionLog::undoLast` over a procedure entry throws and leaves the history as it was | Replaying silently |
| The journal fields round-trip | An entry with `touched` and `commit` survives `toJson`/`fromJson`; a line without them reads as empty | Dropping the fields |
| Effects closed set | `changesInstance` on a procedure, and `changesInstanceOf<M>` for a stateless `M` or on an ordinary action, are refused with `EffectsRegistrationError` | Accepting them |
| A client registers a procedure without its function | A `MORPH_CLIENT_ONLY` program registers one procedure with `BRIDGE_REGISTER_PROCEDURE` over a declared, undefined `fn`, and one with `BRIDGE_REGISTER_PROCEDURE_FOR_CLIENT`; it links and both ids are registered | A client form that references `fn` |
| One handler's procedures run one after another | Two executes through one handler: the second's body starts after the first's ended | A host that does not serialise |
| Local and remote agree | Every row above that does not need a second connection runs on both backends from one test body | A backend-specific path |
| A call after the end throws | A handle copied out of the procedure | Calling into freed memory |
| Overlapping calls on one handle throw | Two un-awaited calls on one handle | Running both |
| `lims` postings | Invoice posting and goods receipt as procedures: a failure between the halves leaves no row and no hole in the number series; the accountant's watch is told; a principal without the `service` role is refused by the procedure's guard | — |

## Out of scope

Snapshots or automatic rollback of model memory; a database abstraction; work
spanning several server processes; scheduled or background jobs; a procedure
acquiring instances on a remote server.

## Cross-references

- [backend.md](backend.md): execute admission, fan-out, `LimitPolicy`.
- [coroutines.md](coroutines.md): Task handlers, the action gate, execute
  deadlines.
- [shared_instances.md](shared_instances.md): keyed instances, the directory,
  hydration, reclaim actions.
- [action_guards.md](action_guards.md): the guard a procedure's action runs.
- [post_commit_tail.md](post_commit_tail.md): why a committed write is not
  reported as a failure.
- [../journal/journal.md](../journal/journal.md): `LogEntry`, replay, the
  data-at-rest contract.
- [../concurrency_and_lifetimes.md](../concurrency_and_lifetimes.md): strands and
  cancellation.
- [../../KEEPING-SCREENS-CURRENT.md](../../KEEPING-SCREENS-CURRENT.md): records
  and effects.
