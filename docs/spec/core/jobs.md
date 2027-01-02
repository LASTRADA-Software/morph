# Jobs — work that outlives the call that started it

A **job** is one piece of work the server keeps in a store and runs until it ends: started by a schedule, by a
user, or by an action that queued it with its own write. It runs a registered action in steps, saves its progress
after each, goes on after a restart, and keeps its result until someone fetches it or it expires.

| Header | Holds |
|---|---|
| `include/morph/jobs/job.hpp` | The types, the registration and `prepare` |
| `include/morph/jobs/job_store.hpp` | `IJobStore` and `MemoryJobStore` |
| `include/morph/jobs/jobs_config.hpp` | `JobsConfig` |
| `include/morph/jobs/jobs_control.hpp` | `JobsControl` and `stepKey` |
| `include/morph/testing/job_store_conformance.hpp` | `jobStoreConformance` |
| `include/morph/jobs/schedule.hpp` | `Schedule`, its triggers, and `IZoneRules` |
| `include/morph/jobs/jobs.hpp` | `Jobs`, the model `morph.Jobs`: `Start` and its other actions, with their results |
| `include/morph/ui/author_jobs.hpp` | `jobsList`, the jobs list of a screen |

## Contents

- [The problem](#the-problem)
- [The shape of it](#the-shape-of-it)
- [API surface](#api-surface)
- [Steps](#steps)
- [Repeating a step](#repeating-a-step)
- [Whose work it is](#whose-work-it-is)
- [Starting a job](#starting-a-job)
- [Queueing with a data change](#queueing-with-a-data-change)
- [Schedules](#schedules)
- [Lanes: what never overlaps](#lanes-what-never-overlaps)
- [Failure and retry](#failure-and-retry)
- [Cancel and pause](#cancel-and-pause)
- [Restart, upgrade and shutdown](#restart-upgrade-and-shutdown)
- [Results and files](#results-and-files)
- [Following jobs](#following-jobs)
- [Who may do what](#who-may-do-what)
- [Sharing the server with users' calls](#sharing-the-server-with-users-calls)
- [The store](#the-store)
- [Journal](#journal)
- [States and interleavings](#states-and-interleavings)
- [Lifetime](#lifetime)
- [Limits](#limits)
- [Key scope](#key-scope)
- [Closed sets](#closed-sets)
- [Local and remote](#local-and-remote)
- [Platform](#platform)
- [Decode and round-trip](#decode-and-round-trip)
- [On screen and accessibility](#on-screen-and-accessibility)
- [The lims billing run against this design](#the-lims-billing-run-against-this-design)
- [Decisions](#decisions)
- [Alternatives considered](#alternatives-considered)
- [Tests](#tests)
- [Out of scope](#out-of-scope)
- [Cross-references](#cross-references)

## The problem

An action answers one call. Work that must begin with nobody connected, or that takes longer than a caller waits,
has no home:

| Need | What an application does without jobs |
|---|---|
| Begin at a time | A timer in the server's `main`, an internal client and a scheduler class per module |
| Go on after a restart | A cursor table per module, and code that looks for unfinished rows |
| Outlast the call | A runner of its own; a dropped connection loses the result |
| Show progress, cancel, fetch a file later | A jobs model of its own, with start, snapshot and history |

## The shape of it

- **A job is a row; a step is a dispatch.** The store holds the job. The server's **runner** reads due jobs and
  dispatches their action, once per step. Every step is an ordinary execution of a registered action: validated,
  authorized, guarded, journaled and fanned out as any other.
- **A model does not know about jobs.** An action does one step and returns. It never schedules, waits for or
  reaches the runner. An action that wants later work writes a row
  ([Queueing with a data change](#queueing-with-a-data-change)), which is data.
- **One machinery, two sides.** Scheduled work and user-started work differ in who started the job and whose rights
  it has, and in nothing else.
- **morph ships no database code.** The application implements the store; morph ships one in memory and the
  conformance suite every store must pass.

## API surface

```cpp
namespace morph::jobs {

struct Progress {
    std::int64_t done = 0;
    std::int64_t total = 0;                  // 0: not known
    std::string code;                        // optional: a catalogue key saying what is being done
    std::vector<model::RefusalArg> args;     // its arguments, as a refusal's
};

/// What a stepped action returns. Exactly one of `result` and `next` is engaged.
template <typename R, typename C>
struct Step {
    std::optional<R> result;                 // the job is finished
    std::optional<C> next;                   // where the next step starts
    Progress progress;
};

/// A file as a job's result. Its bytes never enter JSON.
struct File {
    std::string name, type, bytes;
    std::int64_t size = 0;                   // set by the framework, for whoever reads the JSON
};

enum class Lane : std::uint8_t { Free, PerPrincipal, PerAction };

/// The action may be run again for the same step. How often, and how soon.
struct Repeat {
    int attempts = 5;                                  // per step, the first included
    std::chrono::milliseconds first{10'000};           // doubled after each failure
    std::chrono::milliseconds most{3'600'000};
};

struct JobOptions {
    bool startable = false;                            // a client may start it
    Lane lane = Lane::Free;
    std::optional<Repeat> repeat;                      // absent: no step is ever run again by itself
    std::chrono::milliseconds stepTimeout{600'000};
    std::chrono::seconds keepFor{604'800};             // after it ended
};

enum class JobState : std::uint8_t { Queued, Running, Paused, Succeeded, Failed, Cancelled };

/// The row. The application's store keeps every member and reads only those marked *.
struct JobRecord {
    std::string id;                          // *
    std::string principal;                   // *
    std::string dedupKey;                    // * unique with `principal` when not empty
    std::string lane;                        // * empty: none
    JobState state = JobState::Queued;       // *
    bool begun = false;                      // * it took a step since it was queued: it holds its lane
    time::Timestamp createdAt, readyAt;      // * readyAt: not before this
    time::Timestamp startedAt, finishedAt;   // * finishedAt
    time::Timestamp expiresAt;               // * set when it ends
    std::string schedule, startedBy;         // *
    std::string modelType, actionType;       // *
    std::string payload, schema;             // the cursor is in `payload`, as `resume`
    std::string locale;
    std::map<std::string, std::string> metadata;
    Requested requested = Requested::Nothing;   // Nothing, Pause, Cancel
    std::int64_t step = 1;                   // the number in the step's key
    std::int32_t attempt = 0;                // how often this step was started
    bool mayHaveRun = false;                 // `Failed`, and what its last step wrote is not known
    Progress progress;
    std::optional<JobError> error;           // code, args, message
    std::string result;                      // JSON
    std::optional<JobFile> file;             // ref, name, type, size
};

struct PrepareOptions {
    std::string principal;
    bool anonymous = false;                  // allows an empty principal
    std::string dedupKey;
    time::Timestamp readyAt;                 // empty: at once
    std::string locale;
};

/// Builds the row of a job, for the caller to store in its own transaction. Touches nothing.
template <typename Model, typename Action>
[[nodiscard]] JobRecord prepare(Action const& action, PrepareOptions options);

/// "<job id>#<step>" inside a job's step, empty anywhere else.
[[nodiscard]] std::string_view stepKey() noexcept;

struct TimeOfDay { int hour = 0; int minute = 0; };
struct LastDay {};
struct Every   { std::chrono::seconds period; };
struct Daily   { TimeOfDay at; std::string zone; };
struct Weekly  { std::vector<std::chrono::weekday> days; TimeOfDay at; std::string zone; };
struct Monthly { std::variant<int, LastDay> day; TimeOfDay at; std::string zone; };   // 1 to 28, or the last
using Trigger = std::variant<Every, Daily, Weekly, Monthly>;

enum class Missed  : std::uint8_t { RunOnce, Skip };
enum class Overlap : std::uint8_t { Skip, QueueOne };

/// `schedule<Model>(id, trigger, principal, action)` fills it.
struct Schedule {
    std::string id;
    Trigger trigger;
    std::string principal;
    Missed missed = Missed::RunOnce;
    Overlap overlap = Overlap::Skip;
    /* the action's ids, payload and fingerprint */
};

struct JobsConfig {
    std::shared_ptr<IJobStore> store;                  // required
    std::vector<Schedule> schedules;
    std::shared_ptr<ui::IFileStore> files;             // required when a registered job returns a File
    std::shared_ptr<IZoneRules const> zones;           // null: the platform's
    std::shared_ptr<exec::IExecutor> storeWork;        // null: the server's worker pool
    std::size_t maxRunning = 2;
    std::size_t maxUnfinishedPerPrincipal = 20;
    std::size_t maxKeptPerPrincipal = 200;
    std::chrono::milliseconds pollInterval{1'000};
    std::chrono::milliseconds shutdownGrace{5'000};
};

/// The framework model clients reach jobs through. Type id "morph.Jobs".
struct Jobs;

}  // namespace morph::jobs

// After the action's BRIDGE_REGISTER_ACTION. OPTIONS is a constant expression of type JobOptions; left out, they are
// the defaults.
BRIDGE_REGISTER_JOB(Model, Action, OPTIONS)
```

`ServerConfig::jobs` and `LocalBackend::setJobs` take a `JobsConfig`. A backend without one runs no job, and an
application that never sets it pays nothing.

```cpp
struct ExportSamples {
    SiteId site;
    std::optional<ExportCursor> resume;      // where this step starts; absent on the first
};
morph::jobs::Step<ExportSummary, ExportCursor> SampleExportModel::execute(ExportSamples const& action);

BRIDGE_REGISTER_ACTION(lims::SampleExportModel, lims::ExportSamples, "ExportSamples")
BRIDGE_REGISTER_JOB(lims::SampleExportModel, lims::ExportSamples,
                    (morph::jobs::JobOptions{.startable = true, .lane = morph::jobs::Lane::PerPrincipal,
                                            .repeat = morph::jobs::Repeat{}}))
```

## Steps

An action is **stepped** when it returns `Step<R, C>` and has a member `std::optional<C> resume`. Any other
registered action, a procedure included, is a job of **one step** whose result is the action's.
`BRIDGE_REGISTER_JOB` refuses at compile time an action with one of the two and not the other, and one whose two
cursor types differ. A member `resume` that is no `std::optional` is the action's own and means nothing here.

- **The runner carries the cursor.** The first step runs the payload as it was queued. After a step that returns
  `next`, the runner stores it with the progress, and the next step runs the same payload with `resume` set to it.
- **Nothing is held between steps.** No strand, gate, instance, thread or slot belongs to a job while no step of it
  runs, so users' actions run between any two steps.
- **A step must move.** A step that returns both of `result` and `next`, or neither, ends the job `Failed` with
  `morph.jobs.badStep`. A `next` whose JSON equals the `resume` the step was given ends it `Failed` with
  `morph.jobs.noProgress`: repeated, it would never end.
- **Progress is reported between steps, not inside one.** A job of one step shows that it runs and no fraction.
  `done` below 0, `total` below 0, and `done` above a known `total` are clamped to the nearest valid value.
- **The model's instance.** What a step runs on depends on the model, and the set is closed:

| The model | The step runs on |
|---|---|
| Stateless (`ModelFacts<M>::stateless`) | A temporary, destroyed after the step |
| `procedure::Procedures` | A temporary host |
| Keyed, and the action's payload carries the key (`BRIDGE_KEY_FROM`) | The live shared instance of that key, attached for the step and released after it |
| Keyed, and the action does not carry the key in its payload | Refused at compile time |
| Neither keyed nor stateless | Refused at compile time: there is no one instance to mean |

A step on a shared instance goes through its action gate, behind the actions already queued there.

**An action that can hold a `morph::Secret` is refused at compile time.** A job stores its action until it has run,
so the value would stand in the store ([secret.md](../util/secret.md)).

## Repeating a step

A step commits in the application's store, and the runner then saves the job's row. They are two writes. When the
process ends between them, or while the step runs, nobody can tell from the row whether the step took effect. What
happens then is the action's choice, made where it is registered as a job:

| | `repeat` set: **repeatable** | `repeat` absent, the default: **not repeatable** |
|---|---|---|
| Promise | A step runs at least once | A step runs at most once, unless a person says otherwise |
| The process ends during a step | The step runs again, with the same `resume` | The job is `Failed` with `morph.jobs.interrupted`, and waits for a person |
| The step throws, other than to refuse | It is tried again, up to `attempts` times | The job is `Failed` with that error |
| The process ends between two steps | The next step runs | The same: no step was interrupted |

**The default is not to repeat.** An author who forgets the option gets a job that stops and says so, not a payment
made twice. A job of an action that is not repeatable still survives a restart while it waits and between its steps;
only the interrupted step is not guessed about.

**The rule for authors of a repeatable action: a step must have the same effect run twice as run once.** The framework
cannot check it. Two ways fit:

- *Claim what the step works on*, by a conditional update in the step's transaction that requires it still to be
  undone, as the billing run claims an item.
- *Record the step's key* in the same transaction. `jobs::stepKey()` is `"<job id>#<step>"`. It is the same on every
  retry of a step and after every restart, and it differs between steps, so it is the id
  `morph::offline::applyOnce` guards a write with.

`stepKey()` reads the run's `RunOrigin`, which no client can set. It is empty in an ordinary execute, and a write
guarded by an empty key is not guarded.

**After an interrupted step that is not repeatable**, a person looks at what was done and chooses:

- **Run it again.** `RetryJob` asks first, with the question `morph.jobs.mayRepeat` and the answers `repeat` and
  `cancel` ([confirmations.md](confirmations.md)), `cancel` being suggested. Only `repeat` queues the job.
- **Leave it.** The job stays `Failed`, or is dismissed. If the step did take effect and the job had more to do, its
  cursor is lost with the step, so the rest is started as a new job.

The question is asked whenever the row has `mayHaveRun` set. The runner sets it when a step of an action that is not
repeatable ended in any way but a success, a refusal or a payload error, or before its action was reached. A `JobView`
carries it, so a list can say "may have taken effect" beside the failure.

The runner goes by the options of the build that is running, not of the one that queued the job.

## Whose work it is

Every job has a **principal**: the one its steps run as and the one it belongs to.

| Started by | Principal |
|---|---|
| A client's start | The verified principal of the start |
| A schedule, or "run now" on it | The schedule's declared principal |
| `prepare` | The one named in `PrepareOptions`; an empty one throws `std::invalid_argument` unless `anonymous` is set |

- **The session a step sees** has the job's `principal`, and the `locale` and `metadata` of the start. Its
  `requestId` is the step's key. Its `token` and `answers` are empty: a token is never stored, because it would
  outlive its expiry in a database.
- **The server vouches for the principal**, so a step is not authenticated. It is **authorized anew**, before every
  step, by a hook of its own:

```cpp
// IAuthorizer. `ctx.principal` is the job's, vouched for by the server; `ctx.token` is empty.
[[nodiscard]] virtual bool authorizeJob(Context const& ctx, std::string_view modelType,
                                        std::string_view actionType) const { return false; }
```

- **The default refuses.** An authorizer that decides from the token's claims has none to decide from, and must not
  be read as having agreed. `AllowAllAuthorizer` answers `true`. An application that reads roles from its own tables
  answers as its `authorize` does.
- **Rights taken away stop the job.** A refusal by `authorizeJob`, `authorizeInstance` or the action's guard ends
  the job `Failed` at that step and is not retried. What earlier steps committed stays.
- **A service principal is a name**, declared in the schedule. It needs no token and no internal client. The
  application must keep the name out of its sign-in, as it does for any reserved principal, and grants it rights
  like anyone's.

## Starting a job

`BRIDGE_REGISTER_JOB` with `startable` registers one more action, `jobs::Start<Action>`, on the model `morph.Jobs`,
with the id `Start.<the action's id>`. Its JSON, schema, computed fields and validator are the action's own, so a
form, a screen's mutation and an agent's tool start a job exactly as they run an action. Its result is a `JobView`,
returned as soon as the row is stored.

```cpp
BridgeHandler<morph::jobs::Jobs> jobs{bridge, gui};
jobs.execute(morph::jobs::Start{ExportSamples{.site = site}}).then([](morph::jobs::JobView const& job) { /* … */ });
```

A start is refused, and stores nothing, at the first of these that fails:

1. `IAuthorizer::admit(session, <the action's model>, <the action's id>)`. A start is authorized as the action it
   starts, not as an action of `morph.Jobs`.
2. `authorizeJob` for the same pair, so that a job that could never run is refused to the person who asks.
3. The action's validator.
4. The action's guard, when it is the payload form. The model form is judged by each step, which has the instance.
5. `resume` is absent; otherwise `morph.jobs.resumeGiven`. A cursor is the runner's to set.
6. The principal has fewer than `maxUnfinishedPerPrincipal` unfinished jobs; otherwise `morph.jobs.tooMany` with the
   argument `limit`.

A UI service that decides which actions a screen or a file upload may use judges a `Start` the same way.

The start is defined in `jobs/jobs.hpp`, which a program that registers a `startable` job includes. The ids of the
startable actions share one namespace, so a second one with an id already taken is refused at registration.

An action not registered as `startable` has no `Start` action, and naming one is an unknown action. The action
itself stays callable as before. An action that must run only as a job checks `currentOrigin()->kind == "job"` in
its guard.

**An action that asks a question** ([confirmations.md](confirmations.md)) finds nobody to answer it in a step: the
job ends `Failed` with the question's code. Ask before starting.

**A start whose reply is lost** may have stored its job. The client lists its jobs after a reconnect rather than
starting again. `repeat` does not help here: a second start is a second job.

## Queueing with a data change

An action or procedure queues a job in its own transaction by writing the row itself:

```cpp
Lightweight::SqlTransaction transaction{mapper.Connection(), Lightweight::SqlTransactionMode::ROLLBACK};
auto const run = startRun(mapper, company);
insertJob(mapper, morph::jobs::prepare<BillingRunModel>(DraftBillingRun{.run = run},
                                                        {.principal = std::string{kSchedulePrincipal},
                                                         .dedupKey = "billing-run:" + std::to_string(run)}));
transaction.Commit();
```

- **The change and the job commit together or not at all.** `insertJob` is the application's, the same function its
  `IJobStore::insert` uses. `prepare` only builds a value: it reads no store and wakes nobody.
- **The runner finds the row** at its next poll, at most `pollInterval` after the commit. The application may shorten
  that with `RemoteServer::wakeJobs()`, from any thread, after the commit. Losing the wake loses nothing.
- **`dedupKey`** makes a second insert of the same job a no-op, for as long as the first row is kept.
- **`readyAt`** in `PrepareOptions` delays the first step to an instant.

**This is not a second way to deliver events.** Between modules, a fact travels as an outbox row through
`OutboxRelay` and `EventRouter` ([journal.md](../journal/journal.md#delivering-events-to-actions-journaleventrouter)),
and that stays the one mechanism:

| The writer | Uses |
|---|---|
| States a fact, and does not know who acts on it | An outbox event |
| Asks for one named piece of work of its own module, or is code that composes modules | A job row |
| Consumes an event with work too long for the relay to wait for | A route whose consumer inserts a job, with the event's `idempotencyKey` as the `dedupKey` |

A job row must not be used to tell another module that something happened: it names one action, so a second consumer
could not be added without changing the writer.

## Schedules

Schedules are declared in `JobsConfig`, in code. The store holds only what changes: the last occurrence and whether
the schedule is paused. When an occurrence comes, the runner queues a job of the schedule's action.

**Triggers.** Four kinds, as typed values rather than a cron line, so that a mistake is a compile error or is refused
when the server starts:

| Trigger | Occurs |
|---|---|
| `Every{period}` | At each whole multiple of `period` since the Unix epoch, so it neither drifts nor depends on when the server started. 1 s to 366 days |
| `Daily{at, zone}` | Once per calendar day of the zone |
| `Weekly{days, at, zone}` | Once on each named weekday; at least one, none twice |
| `Monthly{day, at, zone}` | Once a month, on day 1 to 28 or `LastDay`. 29 to 31 are refused, since some months lack them |

`at` is an hour and a minute. `zone` is an IANA name and is required. `UTC` works on every platform.

**Daylight saving.** A calendar trigger must occur exactly once on each of its days:

- A local time the clock **skips** occurs at the first instant after the gap. `02:30` in Berlin on 28 March 2027
  occurs at `01:00Z`, which the clock there shows as 03:00.
- A local time the clock **repeats** occurs at the first of the two. `02:30` on 31 October 2027 occurs at `00:30Z`.

**What is late.** An occurrence noticed more than 60 s after its time is **missed**: the server was down, or its
clock jumped.

- `Missed::RunOnce` queues one job, however many occurrences were missed.
- `Missed::Skip` queues none and waits for the next one.
- An occurrence at most 60 s late is not missed and is queued under both.

**Rules.**

- An occurrence must be queued at most once. Its job's `dedupKey` is `schedule:<id>@<its UTC instant>`, and the job
  is stored before the schedule's last occurrence, so a crash between the two repeats the insert and stores nothing.
- An occurrence not later than the last one is never queued, so a clock set back repeats nothing.
- **A new schedule starts from now.** The first time an id is seen, its last occurrence is set to the current
  instant. Nothing that precedes the schedule is missed.
- **Pausing** a schedule stops its occurrences; a job already queued goes on. **Resuming** sets the last occurrence to
  now: what fell in the pause was not wanted, and is not missed.
- **"Run now"** queues a job at once, as the schedule's principal, and records who asked in `startedBy`. It leaves the
  last occurrence alone. With an unfinished job of the schedule it is refused with `morph.jobs.alreadyRunning`.
- **A changed trigger** applies from the last occurrence on. **A removed schedule** keeps its state in the store and
  does nothing; its queued jobs still run. Declared again, it goes on from that state.

## Lanes: what never overlaps

A job may be in a **lane**. Of the jobs in one lane, at most one has begun and not ended, and this holds between steps,
during a retry wait, while it is paused, and across a restart.

| The job | Its lane |
|---|---|
| Of a schedule | The schedule's, whatever the action's `lane` says |
| `Lane::PerPrincipal` | One per action and principal |
| `Lane::PerAction` | One per action |
| `Lane::Free` | None |

- A lane's name is made of the ids and the principal so that different ones never give the same name, whatever
  characters they hold.
- A job that finds its lane taken waits, `Queued`, in the order of creation. A job paused before it began does not
  hold the others up.
- **For a schedule**, `Overlap::Skip` queues nothing when an occurrence finds an unfinished job of the schedule, and
  the occurrence is spent. `Overlap::QueueOne` queues one behind it, and nothing more while one waits.
- No option lets a schedule overlap itself.

## Failure and retry

What a step's exception means depends on its kind, and the set is closed:

| The step ended with | The job |
|---|---|
| An `ActionRefusal`, `ConfirmationRequired` included | `Failed` at once: the application said no, and would again |
| A validation, decode or bounds error the framework raised about the payload | `Failed` at once |
| A refusal by an authorizer | `Failed` at once, `morph.jobs.unauthorized` |
| `OperationCancelled`, after a cancel, a pause or a shutdown | As those sections say; not a failure |
| "too many models", or a store that failed before the dispatch | The action was not reached: the attempt is given back and the step waits 10 s, repeatable or not |
| Any other exception, or a stop by the timeout | Repeatable: the step is tried again, then `Failed`. Not repeatable: `Failed` at once |

- **Attempts count per step.** The count is stored **before** the step is dispatched and set to 0 when it succeeds.
  So a row that is due with an attempt counted and no step in flight was interrupted.
- **An interrupted step** of a repeatable action uses up its attempt, so that a step that brings the process down does
  not do so for ever. With its attempts used, or of an action that is not repeatable, the job becomes `Failed` with
  `morph.jobs.interrupted` and is not dispatched.
- **The wait** before attempt *n* + 1 is `first` · 2^(*n* − 1), at most `most`. A waiting job holds no slot.
- **After the last attempt** the job is `Failed`, with the last error, its cursor and its progress.
- **A step whose write is committed but not reported** (`ActionRecordingError`, `ProcedureApplyError`) is treated as any
  other exception: its result, and with it the cursor, is lost.
- **What the job keeps of an error**: an `ActionRefusal`'s code and arguments; otherwise the text a client would be
  sent, redacted with a reference, while the server's log has the exception under that reference
  ([security.md](../security.md#what-an-error-reply-reveals)).
- **`stepTimeout`** asks a Task handler to stop, and its `OperationCancelled` counts as an attempt that failed with
  `morph.jobs.timeout`. An ordinary
  handler cannot be interrupted: its slot stays taken until it returns, and what it returns then counts.
- **Trying again by hand** (`RetryJob`) takes a `Failed` job back to `Queued` with its attempts at 0. It goes on from
  the step that failed, once its lane is free; finished steps are not repeated. When `mayHaveRun` is set, it
  [asks first](#repeating-a-step).
- **A failed job holds nothing up.** Its lane is free, so the next occurrence of its schedule runs.

## Cancel and pause

| Verb | No step running | A step running |
|---|---|---|
| `CancelJob` | `Cancelled` at once | The request is stored, a Task handler is asked to stop, and no further step starts. When the step ends, the job is `Cancelled` |
| `PauseJob` | `Paused` at once | The request is stored; the step is **not** asked to stop. When it ends, its cursor is saved and the job is `Paused` |
| `ResumeJob` | `Running` if it has begun, else `Queued` | Withdraws a stored pause |

- **Finished work wins.** A last step that returned its `result` ends the job `Succeeded`, though a cancel or a pause
  was asked for meanwhile: to call it cancelled would deny what was committed. A step that failed for good is `Failed`
  for a pause, and `Cancelled` for a cancel.
- **Cancelling undoes nothing.** What the steps committed stays, and the progress says how far they came.
- A cancel replaces a pause request. A pause never replaces a cancel request.
- Each verb is idempotent while the job is unfinished. On a finished job each is refused with `morph.jobs.finished`.

## Restart, upgrade and shutdown

**Start.** The runner takes no step before the first `RemoteServer::wakeJobs()`, since a step holds the server and a
server cannot be held inside its own constructor. morph's transports call it when they begin to listen, and so does the
first envelope the server is given, so only a host with a transport of its own, which must work with nobody connected,
calls it itself. A `LocalBackend` starts when it has both its jobs and its `Bridge`.

**Restart.** The rows are all the runner needs, and it makes no recovery pass: a row left `Running` is due like any
other. It goes on at its next step, or, when a step was interrupted, as [Repeating a step](#repeating-a-step) says. A
cancel stored before the crash comes first, then an interruption that fails the job, then a stored pause.

**Upgrade.** A row stores its payload with the payload's fingerprint, as a journal entry does
([journal.md](../journal/journal.md#payload-schema-fingerprint)). Before each step the runner compares it with this
build's:

- Equal: the step runs.
- Different, with a migration in `defaultPayloadMigrations()` for that model, action and fingerprint: the payload,
  cursor included, is rewritten and the row is saved in the new shape with the next save.
- Different without one, or an action this build does not register: the job is `Failed` with `morph.jobs.payloadChanged`
  or `morph.jobs.unknownAction`, and nothing is dispatched. A later build that has the migration takes it up through
  `RetryJob`.

It is refused rather than guessed because a renamed field would decode as its default and run different work.

**Shutdown.** After `RemoteServer::beginShutdown()`:

- No step starts and no occurrence is queued.
- A running step may finish. `shutdownGrace` later a Task handler of a **repeatable** action still running is asked to
  stop. It then unwinds, and the attempt it used is given back: a deployment is not a failure.
- A step that is not repeatable is never asked to stop by a shutdown, since stopping it halfway is what would leave its
  effect unknown. The drain waits for it up to its deadline.
- `drainedWithin` counts a running step as an execute until its row is saved. So `true` means that every job is in the
  store as it stands.
- If the process ends first, the restart rule applies.
- `RemoteServer::stopTimers()` also lets no further step start: without timers a step has no timeout. A step holds the
  server, so a host that drops one without either call keeps it for as long as jobs are due.

## Results and files

- **A value** is the action's result, or `Step::result`, kept as JSON in the row. `GetJobResult` returns it, and
  `jobs::resultOf<Action>(reply)` decodes it. A `JobView` does not carry it, so a list stays small.
- **A file** is a job whose result type is `jobs::File`. The runner takes the bytes from the result before it is
  serialised, so the reply, the journal and the row hold only its name, type and size. It gives them to
  `JobsConfig::files` for the job's principal, and the `JobView` carries the reference, which the client downloads
  with `FileTransfer` as any file ([service.md](../ui/service.md#files)) when the server's `UiService` has the same
  store. A caller who is not the job's principal sees the file without its reference.
- An action with a `File` result that runs outside a job is refused with `morph.jobs.onlyAsJob`: its caller would get a
  name and no bytes. `replay()` runs it all the same, and drops the bytes.

**A job's file outlives its principal's session**, unlike other files, so `IFileStore` gains:

```cpp
[[nodiscard]] virtual bool keepsFiles() const noexcept { return false; }
// Files `bytes` under (principal, key) until `discardKept`. The same key again replaces the file and its reference.
[[nodiscard]] virtual std::expected<std::string, FileError> keep(std::string const& principal, std::string const& key,
                                                                 FileInfo info, std::string bytes);  // default: refused
virtual void discardKept(std::string const& principal, std::string const& key);
```

These run where the job store runs (`storeWork`), so a store may block in them.

- `releasePrincipal` and `discard` must leave a kept file alone. A kept file counts for its principal's quota.
- The key is the job's id. A step that ran twice therefore leaves one file, not two.
- When a registered job has a `File` result, a `JobsConfig` whose `files` is null or whose `keepsFiles()` is false is
  refused as an invalid one is, at the start, not when the first export ends.
- A file the store refuses ends the job `Failed` with `morph.jobs.file` and the store's reason as the
  argument `reason`: a `fileErrorText`, or `unavailable` when the store threw. It is not retried. The step's own writes
  stay, so for an action that is not repeatable `mayHaveRun` is set.
- **A file its store lost**, as `MemoryFileStore` does with the process, makes a download `not found`. An application
  whose jobs survive a restart needs a file store that does too.

**Keeping and expiring.** A finished job is kept for `keepFor` and then removed, its file first. A job whose file the
store cannot drop stays until a later sweep can, and holds up no other. Fetching does not
remove it. Its owner removes it earlier with `DismissJob`. Past `maxKeptPerPrincipal`, the principal's oldest finished
job is removed. The journal is the permanent record; the store is not.

## Following jobs

`morph.Jobs` has these actions beside the `Start` ones. The id of each is `Morph_` and its name, such as
`Morph_ListJobs`: action ids are one namespace for a whole program, and an application may well have a `CancelJob`.

| Action | Result |
|---|---|
| `ListJobs{state?, all, before?, limit}` | Newest first: the caller's own, or those of every action the caller operates with `all`; `limit` 1 to 100, 50 by default. `next` is the `before` of the next page, absent on the last |
| `GetJob{id}`, `GetJobResult{id}` | One `JobView`; its result, refused with `morph.jobs.unfinished` before the job ends and `morph.jobs.noResult` when it did not succeed |
| `CancelJob`, `PauseJob`, `ResumeJob`, `RetryJob` `{id}` | The `JobView` after it |
| `DismissJob{id}` | Removes a finished job; an unfinished one is refused with `morph.jobs.unfinished` |
| `ListSchedules`, `RunScheduleNow`, `PauseSchedule`, `ResumeSchedule` | `ScheduleView`s with the next occurrence; the job queued; the `ScheduleView` |

- **`JobView` is a record**, `Morph_Job`, keyed by `id`: the action, principal, `startedBy`, schedule, state, what was
  requested of it, progress, attempt, when it is retried, `mayHaveRun`, whether the caller operates it, its times, its
  error and its file. States are names, `queued` to `cancelled`, so a client that does not know one can still show it.
  `ScheduleView` is the record `Morph_Schedule`. A screen that shows either stays current with no code, and a client
  that reconnects lists its jobs and finds both the running and the finished ones.
- **A change of a job goes only to connections that may see that job**: its principal's and those of its operators. The
  server narrows it where it re-authorises every recipient. The general `privateKeys` rule would instead make every
  other user's screen fetch again at each step of anyone's job.
- A job's progress is announced at most every 500 ms, and the last of what was held back when that time is over. A
  change of state is announced at once.
- **A job that is new is announced without its key**, and every later change of it with the key: a list that does not
  hold the job yet has no row a key could name, so it would stay without it. A job that an action's transaction queued is
  new when its first step begins.
- **The actions name no record they change**: the runner tells of the change, to those who may see the job, and an
  action's own effects would tell everyone. The reads are not journaled.

## Who may do what

| | The job's principal | An operator | Anyone else |
|---|---|---|---|
| See it, its result; be told of changes | Yes | Yes | `morph.jobs.notFound` |
| Download its file | Yes | No: a file reference is for one principal | No |
| Cancel, retry, dismiss | Yes | Yes | `morph.jobs.notFound` |
| Pause, resume | `morph.jobs.operatorOnly` | Yes | `morph.jobs.notFound` |
| List everyone's; every schedule action | `morph.jobs.operatorOnly` | Yes | `morph.jobs.operatorOnly` |

- **An operator** is whom the authorizer says, per action, so that a role may operate one module's jobs only:

```cpp
[[nodiscard]] virtual bool operatesJobs(Context const& ctx, std::string_view modelType,
                                        std::string_view actionType) const { return false; }
```

  Its default refuses, for `AllowAllAuthorizer` too. A policy that admits every signed-in user to every action must not
  thereby hand them everyone's jobs.
- **Another principal's job answers as one that does not exist**, so an id cannot be probed. So does a schedule whose
  action an operator does not operate.
- **When `operatesJobs` throws**, the action fails as any action does whose check threw, and a change is told only to
  the job's principal.
- An authorizer that decides by model type must admit `morph.Jobs` for these actions.
- **Unauthenticated callers are one principal**, `""`, and share its jobs, as they share its files.
- The application's own server code acts through `RemoteServer::jobs()`, which checks nothing. Its `JobsControl` has
  `cancel`, `pause`, `resume`, `retry`, `dismiss` and `find`; each answers a callback on the runner's strand with the
  job after it, or with the refusal. Its `retry` asks nothing, `mayHaveRun` or not: the code that calls it has decided.
  For schedules it has `schedules`, `pauseSchedule`, `resumeSchedule` and `runSchedule`; an id that is not declared is
  refused with `morph.jobs.notFound`.

## Sharing the server with users' calls

- **At most `maxRunning` steps run at once**, over all jobs. The default is 2. It should be below the number of worker
  threads; at or above it, long steps can hold every thread.
- **A slot is held for one step, not for one job.** After a step the job goes behind every job already due, so a job
  of a thousand steps delays another by one step, not by a thousand.
- **Steps are not users' calls.** `LimitPolicy::executeTimeout` and `maxInFlightExecutes` do not apply to them:
  `stepTimeout` and `maxRunning` do. A server busy with users' calls does not fail a job, and jobs take no user's slot.
  `maxLiveModels` does count a shared instance a step creates; a step it refuses waits and is tried again.
- **An ordinary step holds its thread until it returns.** Keep one well under a second where users wait on the same
  pool. The store's calls run on `storeWork`, never on the server's strand.

## The store

```cpp
class IJobStore {
public:
    virtual ~IJobStore() = default;
    /// Stores `job`, or nothing when a row with its principal and non-empty dedupKey exists.
    /// @return The id of the row that is there now. Throws when another row has the id of `job`.
    virtual std::string insert(JobRecord const& job) = 0;
    virtual std::optional<JobRecord> find(std::string_view id) = 0;
    /// Replaces the row with `job`'s id; nothing when there is none.
    virtual void save(JobRecord const& job) = 0;
    /// At most `limit` rows that may take a step at `now`, the earliest `readyAt` first, none of them in `running`.
    virtual std::vector<JobRecord> due(time::DateTime now, std::span<std::string const> running, std::size_t limit) = 0;
    /// The earliest `readyAt` after `now` of a `Queued` or `Running` row.
    virtual std::optional<time::DateTime> nextReady(time::DateTime now) = 0;
    virtual std::vector<JobRecord> list(JobQuery const& query) = 0;
    virtual std::size_t count(JobQuery const& query) = 0;
    virtual void remove(std::string_view id) = 0;
    virtual std::vector<ScheduleState> schedules() = 0;
    virtual void saveSchedule(ScheduleState const& state) = 0;
};

struct JobPosition { time::DateTime createdAt; std::string id; };
struct JobKind     { std::string modelType; std::string actionType; };

/// The rows that match every member that is engaged.
struct JobQuery {
    std::optional<std::string> principal;            // engaged and empty: the unauthenticated one's
    std::optional<std::vector<JobState>> states;     // one of these; engaged and empty: no row
    std::optional<std::vector<JobKind>> kinds;       // one of these; engaged and empty: no row
    std::optional<std::string> schedule;
    std::optional<time::DateTime> expiredAt;         // `expiresAt` is set and not after this
    std::optional<JobPosition> before;               // older than this
    bool oldestFirst = false;
    std::size_t limit = 100;                         // `count` does not read it
};

struct ScheduleState { std::string id; time::DateTime last; bool paused = false; };
```

- **A row may take a step** at `now` when it is `Queued` or `Running`, its `readyAt` is not after `now`, and its lane is
  free for it: no other unfinished row of the lane has `begun`, and, if it has not begun itself, no older row of the
  lane is `Queued`. Older means the smaller `createdAt`, then the smaller `id`, which also breaks a tie of `readyAt`.
- **`begun`** is set with the first claim and cleared only by `RetryJob`, so that a retried job queues for its lane
  instead of finding itself in it beside another.
- **After the insert only the runner writes a row.** The actions of `morph.Jobs` hand their change to it. A store
  therefore needs no versions and no locks against itself, but `insert` must be safe beside it, since other
  transactions insert.
- **`list`** orders by creation, that is by `createdAt` and then `id`, the newest first unless `oldestFirst` is set.
  A `JobPosition` is a place in that order, so that paging on needs no row to be there still.
- **Each call is atomic, and durable when it returns.** It may block. All of the runner's calls come from one strand.
- **A store that throws** changes no job. Before a step, the step is not dispatched. After a step, the runner keeps the
  outcome and saves it again, waiting 1 s, then twice as long each time up to 60 s; until then the job keeps its slot
  and its lane, and no other step of it starts. If the process ends first, the step was interrupted. A throw
  from `insert` reaches the caller of the start.
- **`MemoryJobStore`** ships for tests and for applications that need no restart. Each of its calls reads all rows.
- **`morph::testing::jobStoreConformance(make)`** is the suite every store must pass; the rules of this section are its
  cases. `make` gives a new, empty store. It returns one line for each check that failed, so any test framework can
  assert that the list is empty. It cannot see whether a call is durable: that takes a new process over the same
  database.

## Journal

A start is one entry of `morph.Jobs`, with the starter's principal. Each attempt of a step is one entry of the action
that ran, exactly as if a client had called it, with the job's principal, `originKind` `job` and `originText` the
step's key. So the entries of one job are found by its id, and a failed attempt is on record beside the one that
succeeded. The runner writes no entries of its own. A job of many small steps writes many entries, which is one reason
to size a batch.

`replay()` treats a step's entry as any entry of that action, its `resume` being part of its payload.

## States and interleavings

`Queued` has not begun; `Running` has begun and not ended, whether or not a step runs at this moment.

| Event \ state | `Queued` | `Running`, no step in flight | `Running`, step in flight | `Paused` | Finished |
|---|---|---|---|---|---|
| Its turn | Its step, `Running` | The next step | — | Nothing | — |
| `CancelJob` | `Cancelled` | `Cancelled` | Requested | `Cancelled` | `morph.jobs.finished` |
| `PauseJob` | `Paused` | `Paused` | Requested | Same | `morph.jobs.finished` |
| `ResumeJob` | Same | Same | Withdraws a pause | Back, due now | `morph.jobs.finished` |
| `RetryJob` | `morph.jobs.unfinished` | `morph.jobs.unfinished` | `morph.jobs.unfinished` | `morph.jobs.unfinished` | `Failed`: `Queued`, after a question when `mayHaveRun`. Others: `morph.jobs.notFailed` |
| `DismissJob` | `morph.jobs.unfinished` | `morph.jobs.unfinished` | `morph.jobs.unfinished` | `morph.jobs.unfinished` | Removed |
| Its principal loses the right | `Failed` at its turn | `Failed` at its turn | The step finishes, then as before it | `Failed` once resumed | Kept; it stays theirs |
| Its owner's connections close | Goes on | Goes on | Goes on | — | Kept |
| `beginShutdown` | Kept | Kept | Finishes or is stopped, saved | Kept | Kept |
| The process ends | Kept | Kept | Repeatable: the step runs again, or `Failed` with its attempts used. Not repeatable: `Failed` | Kept | Kept |
| An occurrence of its schedule | `Overlap` | `Overlap` | `Overlap` | `Overlap` | Queued |
| `RunScheduleNow` | `morph.jobs.alreadyRunning` | `morph.jobs.alreadyRunning` | `morph.jobs.alreadyRunning` | `morph.jobs.alreadyRunning` | Queued |

## Lifetime

- **A row** lives from its insert until it expires, is dismissed, or is pushed out by `maxKeptPerPrincipal`. An
  unfinished row is never removed by the framework.
- **A kept file** ends with its row, and is discarded before it. A crash between the two leaves the row, and the next
  sweep repeats the discard, which does nothing for a file that is gone. A job that ends without a result discards what
  an earlier run of its last step had kept.
- **A temporary instance and a shared reference** end with the step that took them, on every exit.
- **The runner** belongs to its backend, starts as [Restart, upgrade and shutdown](#restart-upgrade-and-shutdown) says,
  and ends with it. A running step holds
  the server alive as any execute does.
- **A schedule's state** is never removed by the framework.

## Limits

| Limit | Value | At the edge | One past |
|---|---|---|---|
| `maxRunning` | 2; 1 to 64, inclusive | That many steps run | The next waits |
| `maxUnfinishedPerPrincipal` | 20; at least 1 | The 20th start is stored | `morph.jobs.tooMany`. Every unfinished job of the principal counts; only a start is refused, never a schedule or a `prepare`d row |
| `maxKeptPerPrincipal` | 200; at least 1 | 200 are kept | The oldest finished one is removed |
| A cursor's JSON | 64 KiB, inclusive | Saved | `Failed`, `morph.jobs.cursorTooLarge` |
| A result's JSON | 1 MiB, inclusive | Saved | `Failed`, `morph.jobs.resultTooLarge`: return a file |
| A file | The file store's bound | Kept | `Failed`, `morph.jobs.file` |
| `Repeat::attempts` | 5; 2 to 100 | The last one runs | `Failed` |
| `Repeat::first`, `most` | 10 s, 1 h; 1 ms to 24 h, `first` not above `most` | — | — |
| `stepTimeout` | 10 min; 1 ms to 24 h | An outcome in time is taken | The stop |
| `keepFor` | 7 days; 1 min to 3650 days | Removed at exactly `keepFor` after its end | — |
| `pollInterval`, `shutdownGrace` | 1 s, 5 s; 10 ms to 60 s, and 0 to 60 s | — | — |
| A schedule's id, a `dedupKey` | 1 to 128 bytes, 0 to 256 bytes | Accepted | `std::invalid_argument` |

A `JobOptions` outside its range is a compile error. A `JobsConfig` or `Schedule` outside its range, a null store, a
schedule id used twice, and a zone nobody knows throw `std::invalid_argument` from the server's constructor or
`setJobs`, naming the field or schedule. The size of a cursor or result is checked before it is stored; the step's
write is committed by then, and stays.

## Key scope

- **A job id** is `job:` and 32 random hex digits, unique everywhere. It grants nothing: every path that takes one
  checks the caller against the job's principal.
- **A `dedupKey`** is unique per principal, among the rows still kept. Two principals may use the same one.
  Keys beginning with `schedule:` are the framework's, and `prepare` refuses them.
- **A schedule id** is unique in a store. Two servers must not share a store ([Out of scope](#out-of-scope)).
- **A step's key** is unique everywhere, being a job id and a number.
- **An action** is a job once per model it is registered on. Two different `JobOptions` for one pair are refused at
  registration; the same ones repeated are one registration.

## Closed sets

- States, `Missed`, `Overlap`, `Lane` and the four triggers: a `switch` lists every one. A stored state this build does
  not know leaves the row alone, unrun, and is logged; it is never read as the nearest known one. `JobState` and
  `Requested` are stored as their numbers, which never change their meaning.
- What a step may run on: the table in [Steps](#steps). How a step may end: the table in
  [Failure and retry](#failure-and-retry).
- **Refusal codes**: every code beginning `morph.jobs.` in this document, each worded in the framework's catalogue.

## Local and remote

The rules hold on both, and one test body drives both. An application needs no second path for the in-process case.

| | `LocalBackend` | `RemoteServer` |
|---|---|---|
| Configured by | `setJobs`, once the backend is installed in a `Bridge` | `ServerConfig::jobs` |
| Authorization | None; the guard and the validator still run | As above |
| A job's principal | The session's at the start | The verified one |
| Operator | Nobody; the application calls `LocalBackend::jobs()` | `operatesJobs` |
| Changes | Delivered to the bridge's cache as a `changes` event | Fanned out |
| Ends with | `~Bridge` and `switchBackend`: a step's Task handler is stopped. Repeatable: its attempt is given back. Not repeatable: `Failed`, interrupted | [Shutdown](#restart-upgrade-and-shutdown) |

With `SimulatedRemoteBackend` the server's column applies. A `MORPH_CLIENT_ONLY` build registers the `Start` action's
id and schema and no runner.

## Platform

- **Time zones** come from `std::chrono`'s database where the standard library has one. Where it has none, as under
  Emscripten, only `UTC` is known, and any other zone needs `JobsConfig::zones`. `IZoneRules` answers what a local time
  is in a zone: unique, skipped or repeated, with its instants. The two rules for daylight saving are applied by the
  framework, so every platform agrees; a table of checked-in instants holds them to it.
- **A zone's rules change** with the platform's data. The next occurrence is computed from the last one each time and
  is never stored, so a change applies to every later occurrence.
- **The clock** is `ServerConfig::clock`, read again at least every `clockRecheck`. No rule depends on how long a sleep
  took. Every stored time is UTC with milliseconds.
- **Single-threaded WebAssembly** runs steps on the browser's loop: an ordinary step blocks the page while it runs.

## Decode and round-trip

- `JobRecord` and `ScheduleState` round-trip through JSON unchanged, whatever bytes their texts hold. Text is stored as
  given and never truncated. A store that keeps columns instead must return what it was given, and conformance checks it
  with quotes, control characters and an empty payload object.
- A `JobRecord` is read into a fresh object. A member this build does not know is ignored, one it lacks is its default.
  New members are only ever added.
- `Start<Action>` reads and writes exactly the action's JSON.
- A stored result is read by a client under the action-evolution policy of the wire ([wire.md](wire.md)): it is a reply
  that waited, at most `keepFor`.

## On screen and accessibility

`ui::author::jobsList(screen, options)` puts a **jobs list** on a screen: one row per job, the newest first, with its
name, state, progress and time, and the actions its state allows. It is composed of the existing `table`, `badge`,
`progress`, `button` and `emptyState` kinds, so the Qt Quick and terminal front ends draw it alike and an application
restyles it as any of them. It declares the query and the mutations it needs, and follows the jobs without the screen's
help.

| `JobsListOptions` | Default | Meaning |
|---|---|---|
| `name` | `jobs` | What the names it declares on the screen begin with; two lists on one screen need two |
| `everyones` | `false` | Everyone's jobs, for an operator, with a column for the person |
| `pageSize` | 50 | 1 to `kMaxListed`; another is an `AuthoringError`. Older jobs are a page away |

- **Its words** come from the catalogue: a job's name is `jobs.<action id>`, with the id as the fallback, its progress
  `Progress::code`, its error the refusal's code. No text of the server's is shown as it is: a failure without a code
  reads `morph.failure.generic`. Every `morph.jobs.*` key has the framework's words in English and German
  ([catalogue.md](../ui/catalogue.md#the-frameworks-messages)).
- **What a row allows**: cancel while the job has not ended; dismiss once it has; retry when it failed; download when it
  left a file the reader may fetch; pause and resume for whoever operates it. A cancel or pause that waits for the
  running step is shown beside the state, and a waiting retry with its time.
- **Keyboard**: rows are walked as a table's, and the buttons are in the row's tab order, each named with its job.
  Dismissing moves the focus to the next row, or to the previous one after the last.
- **Announced**: a job of the person's own that ends while the list shows it, politely, with its name and outcome,
  once and without moving the focus. Several that end together are announced as a number. Progress is not announced as it
  moves; it is the accessible value of its row's progress bar, which says "indeterminate" when `total` is 0.
- **Colour never carries a state alone**: the badge has its word.

## The lims billing run against this design

`lims` bills each company once a month. Its server declares one schedule, and billing has two job actions:

```cpp
config.schedules.push_back(morph::jobs::schedule<BillingRunModel>(
    "lims.billing", morph::jobs::Daily{.at = {.hour = 0, .minute = 5}, .zone = "UTC"},
    std::string{kSchedulePrincipal}, StartDueBillingRuns{}));
```

1. **`StartDueBillingRuns`**, a job of one step, finds the companies that are due and, for each, writes the run, its
   items and a `DraftBillingRun` row in one transaction. The unique company and month refuses a second run, so running
   it twice starts nothing twice. It also queues a job for a run it started earlier whose job is gone.
2. **`DraftBillingRun{run, resume}`** drafts the invoice of the run's next pending item, in a transaction with the claim
   of the item and of its lines. It returns the item's id as `next` with `done` of `total`, or the finished run. A
   clerk's `StartBillingRun` queues it too, as the clerk.

Both actions are registered with `repeat`: the unique month and the claims are what makes repeating them safe.

| Guarantee | Where it comes from |
|---|---|
| A run goes on after a restart | The row. The item claim makes the repeated step harmless |
| One invoice per client in effect | The claims of the item and of its lines |
| Progress moves while it runs | Each step is an action with `changes<BillingRunView>`, and the job shows it too |
| A poison item does not stop the run | The refusal is caught and recorded on the item |
| A database failure resumes | The step is retried, with a growing wait |
| It acts only where its principal has the role | The guard of each action, the handler, and `authorizeJob` |
| A day the server was down | `Missed::RunOnce`: one run of `StartDueBillingRuns`, which finds every company due |

The run and item tables are billing's record of what was billed, not a cursor. `SqlJobStore` keeps the rows in the
application's database, and `insertJob` is what a start queues with. The event relay keeps a timer: a relay pass is not
an action.

## Decisions

| # | Question | Decision |
|---|---|---|
| J1 | Calendar syntax | Four typed triggers, no cron text |
| J2 | Daylight saving | Exactly once a day: a skipped time runs right after the gap, a repeated one at its first |
| J3 | How a cancel stops | Both: no further step, and the stop token of a running Task handler |
| J4 | A queued job whose payload type changed | The journal's fingerprint and migrations; without a migration `Failed`, never guessed |
| J5 | How many run, and users' calls | 2 steps at once by default, a slot per step, outside the users' limits |
| J6 | How long history is kept, and who deletes it | 7 days per job by default; the runner removes it, or its owner does sooner |
| J7 | Graceful shutdown | The step finishes, or, when repeatable, is stopped after 5 s with its attempt given back; the drain waits for the save |
| J8 | Who may start, cancel, pause | Start: who may run the action. Cancel: its owner and operators. Pause and schedules: operators |
| J9 | Long work | Steps with a cursor in the payload; nothing held between them |
| J10 | Whose rights a user's job has | The user's, asked again before each step by `authorizeJob`, with no stored token |
| J11 | Events between modules | Stay with the outbox and `EventRouter`; a job row is a request for work |
| J12 | Where a file result lives | In the application's `IFileStore`, kept past the session |
| J13 | Overlap | Never, for a schedule. Lanes for the rest |
| J14 | Whether a step may run twice | The action says so with `repeat`. Without it an interrupted step fails the job, and only a person repeats it |

## Alternatives considered

| Option | Why not |
|---|---|
| One long Task handler with a job context to report through | It holds its instance's gate for its whole run, cannot go on after a restart, and has a model reach into the framework |
| A cron line | Its day of month and day of week combine by "or", it has no zone, and a mistake in it shows on the day it does not run |
| Storing the user's token | It expires before a queued job runs, and a database of live tokens is a worse leak than one of names |
| Asking `authorize` for a step, with the principal filled in | A verifying authorizer refuses for want of a token; one that does not verify would accept a principal it never checked. A new question cannot be answered by accident |
| A user's rights fixed at the start | A right taken away would go on working for as long as the job does |
| Every action repeatable, by rule | Some cannot be: an e-mail sent, a call to another system. The rule would be broken in silence |
| Repeatable by default, with a way out | Forgetting the option would then do the harm |
| Exactly once | It needs the step's write and the job's row in one transaction, and morph has no part in the application's |
| Delivering events as jobs | Two ways to do one thing, and a writer that has to know its consumers |
| A separate thread pool for jobs | A step on a shared instance runs on that instance's strand, which is on the server's pool |

## Tests

Time comes from an injected clock, and no test sleeps. Each names the mutation it must be seen failing on. Every row
that needs no second connection runs on `LocalBackend` and `RemoteServer` from one body.

| Rule | Test | Mutation |
|---|---|---|
| A restart goes on at the interrupted step | End the server after a step's commit and before its save; a new server over the same store finishes; every item is applied once in effect, the finished steps are not run again | Starting again from the first step |
| Nothing is held between steps | An action on the job's shared instance, sent during step 1, runs before step 2 | Keeping the gate |
| A step that is not repeatable runs once | End the server during a step, and between its commit and its save: after the restart the job is `Failed` with `morph.jobs.interrupted` and the action was not called again; ended between two steps, the job goes on; a step that throws is called once; the default options behave so | Treating an absent `repeat` as `Repeat{}` |
| Repeating by hand asks | `RetryJob` with `mayHaveRun` set changes nothing until answered `repeat`; after a refusal or a payload error it does not ask | Queueing without the question |
| A step that was not reached is not a run | A store that throws at the claim, and "too many models": the step runs later, once, `mayHaveRun` not set | Counting them as attempts |
| The step's key | The same on a retry and after a restart, different on the next step, empty in an ordinary execute | Counting attempts into it |
| A step must move | Both, neither, and an equal cursor each end the job with their code | Dispatching again |
| Missed occurrences | Down for three: `RunOnce` queues one, `Skip` none; 60 s late is queued under both, 60.001 s is missed | One job per occurrence |
| An occurrence is queued once | End the server between the insert and the schedule's save | Saving the schedule first; no `dedupKey` |
| The clock set back queues nothing | Set it back over an occurrence | Comparing for inequality |
| Daylight saving | Checked-in instants for a skipped and a repeated time, in a northern and a southern zone, over a year: one per day | Taking the second instant; dropping the skipped day |
| A lane holds between steps, in a retry wait, paused, and after a restart | A second job does not begin in any of the four | Taking the lane from the steps in flight |
| A retried job waits for its lane | Fail A, begin B in the same lane, retry A: A runs after B, and both end | Leaving `begun` set, after which neither runs |
| A schedule does not overlap itself | An occurrence during a run: `Skip` queues none; two under `QueueOne` queue one | Ignoring the lane |
| Attempts and waits | A step failing always runs `attempts` times, at the stated instants, then `Failed` with its error | Counting after the step; not resetting on success |
| A step that ends the process is given up | A row claimed `attempts` times is `Failed` and not dispatched | Counting only reported failures |
| Refusals are not retried | One case for each row of the failure table | Retrying a refusal |
| Rights are asked at every step | Take the right away between two steps: the second does not run and the first's write stays | Asking at the start only |
| The default authorizer refuses | A `SigningAuthorizer` that overrides neither hook: a start is refused, and nobody is an operator | A default of `true` |
| No token is stored | The row of a job started with a token does not contain it | Storing the session whole |
| A start checks as the action does | One case for each of the six checks; the store stays empty | Checking at the first step only |
| Cancel and pause | Each cell of the states table; a cancel that arrives as the last step commits is `Succeeded` | Overwriting the outcome with the request |
| Payload changes | Renamed field without a migration: `Failed`, not dispatched; with one: runs, cursor kept | Decoding leniently |
| Shutdown | A running ordinary step is saved before `drainedWithin` is `true`; a repeatable Task handler is stopped after the grace and its attempt given back; one that is not repeatable is not stopped | Counting the step as drained at its reply |
| A store that throws | At each call, before and after a step: no step runs twice in one process, none is lost, and the runner goes on | Dropping the outcome |
| Slots | With `maxRunning` 1, two jobs of three steps alternate; users' executes at `maxInFlightExecutes` do not fail a step | A slot per job |
| A job is its principal's | Another principal gets `morph.jobs.notFound` from every action, and no event when it changes; an operator gets both | Fanning out to every watcher |
| Files | The bytes appear in no JSON, entry or row; the file survives the owner's last session; a repeated last step leaves one file; expiry removes file and row | Serialising the bytes; `issue` in place of `keep` |
| Bounds | Each row of the limits table, at the edge and one past | — |
| Queueing with a change | A rolled back transaction leaves no job; a committed one runs with no wake; the same `dedupKey` twice is one job, and for two principals two | A `dedupKey` unique across principals |
| The store | `jobStoreConformance` on `MemoryJobStore` and on the store of `lims` | One broken copy per rule |
| `Start` is the action's shape | Its JSON, schema and validator equal the action's, for an action with computed fields and quantities | Nesting the action under a member |
| The jobs list | Walked by keyboard in both front ends; an end is announced once, progress never | — |
| `lims` | Its billing run starts on its day and once, goes on after a restart, passes a poison item, and a watching clerk sees each step | A mutation per case, named above it |

## Out of scope

- **Several server processes over one store.** Each would run every job. Nothing detects it.
- Exactly-once execution, and undoing what a cancelled job committed.
- Schedules that users create at run time. An action that runs daily and reads the application's own table of what is
  due covers them, as billing's days per company do.
- Jobs that wait for other jobs, approval flows, and running external programs.
- Assembling a file from the steps of a job: the action keeps its parts and returns the file in its last step.
- Priorities among jobs.

## Cross-references

- [backend.md](backend.md): admission, fan-out, `LimitPolicy`, shutdown.
- [procedures.md](procedures.md): one operation over several models, which a step may be.
- [coroutines.md](coroutines.md): Task handlers, the action gate, stop tokens.
- [action_guards.md](action_guards.md): the guard each step runs.
- [../session/session.md](../session/session.md): `IAuthorizer`, `RunOrigin`.
- [../journal/journal.md](../journal/journal.md): the outbox, `EventRouter`, fingerprints and migrations.
- [../offline/offline.md](../offline/offline.md): `applyOnce`.
- [../ui/service.md](../ui/service.md): files.
- [../ui/refusals.md](../ui/refusals.md): how a code becomes a sentence.
- [../../KEEPING-SCREENS-CURRENT.md](../../KEEPING-SCREENS-CURRENT.md): records and effects.
