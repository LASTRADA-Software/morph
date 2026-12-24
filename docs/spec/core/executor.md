# Executor framework — design

`morph::exec` provides a small set of executor abstractions that control
*where* and *when* posted tasks run. The design is intentionally minimal:
every executor accepts `std::function<void()>` tasks and guarantees they
execute at some point after `post()` returns, but the concurrency model,
threading, and serialisation semantics differ per implementation.

## Contents

- [Type overview](#type-overview)
- [`IExecutor` — the abstract interface](#iexecutor--the-abstract-interface)
- [`ThreadPoolExecutor`](#threadpoolexecutor)
  - [The queue](#the-queue)
  - [Spin before sleep](#spin-before-sleep)
  - [Sleeping and waking](#sleeping-and-waking)
  - [What the queue costs](#what-the-queue-costs)
- [`MainThreadExecutor`](#mainthreadexecutor)
- [`QtExecutor`](#qtexecutor)
- [Strands: `ModelStrands` and `ModelId`](#strands-modelstrands-and-modelid)
- [Lifetime & ownership](#lifetime--ownership)
- [Thread safety](#thread-safety)
- [Current executor](#current-executor)
- [Owner affinity](#owner-affinity)
- [Owner strands — `OwnerStrand`](#owner-strands--ownerstrand)
- [Owned state — `OwnedState`](#owned-state--ownedstate)
- [The I/O loop — `IoLoop`](#the-io-loop--ioloop)
- [Failure modes](#failure-modes)
- [API reference](#api-reference)
- [Design decisions](#design-decisions)
- [Limitations](#limitations)
- [Cross-references](#cross-references)

## Type overview

The types and the one free function (`runningOn`, with two overloads) are split
across `morph::exec` and `morph::exec::detail` (in `executor.hpp`, `strand.hpp`,
`owner_strand.hpp`, `io_loop.hpp` and `core/detail/`), and `morph::qt` (in
`qt/qt_executor.hpp`):

| Type | Namespace | Purpose |
|---|---|---|
| `IExecutor` | `morph::exec` | Abstract base: a single pure-virtual `post(task)`, and `coreExecutor()`, the executor's stable core-cpp identity. |
| `ThreadPoolExecutor` | `morph::exec` | Fixed-size thread pool, FIFO queue, idle workers spin briefly before sleeping (`PoolOptions`), task exceptions logged (never propagate). |
| `MainThreadExecutor` | `morph::exec` | Collects tasks from any thread, drains on `runFor()` from the owning thread. |
| `QtExecutor` | `morph::qt` | Posts tasks to a Qt event loop; they run on the configured context object's thread (the `QCoreApplication`/GUI thread by default). |
| `TaskQueue` | `morph::exec::detail` (in `core/detail/task_queue.hpp`) | The pool's queue: FIFO, unbounded, any number of posting and taking threads, no lock. See [the queue](#the-queue). |
| `InlineExecutor` | `morph::exec::detail` (in `executor.hpp`) | Runs each task at once on the posting thread; reached through `detail::inlineExecutor()`. Not serial, so never a `Completion`'s owner. |
| `OwnerAffinity` | `morph::exec::detail` (in `core/detail/owner_affinity.hpp`) | The owner check a component that belongs to one executor makes; see [owner affinity](#owner-affinity). |
| `ModelId` | `morph::exec::detail` | Opaque 64-bit identifier for a model instance, used as a strand key. |
| `ModelIdHash` | `morph::exec::detail` | Hash functor so `ModelId` can be an `unordered_map` key. |
| `ModelStrands` | `morph::exec::detail` | One strand per `ModelId` over an `IExecutor`: core-cpp's `core::async::KeyedStrands`, with what morph adds. Tasks with the same `ModelId` never overlap. |
| `CoreExecutorOver` | `morph::exec::detail` (in `executor.hpp`) | A `core::async::IExecutor` over a morph `IExecutor`: how a core-cpp strand's pump reaches it, and what an `ExecutorScope` names. Every `IExecutor` owns one. |
| `TaskResumer` | `morph::exec::detail` | A Task handler's resumer: the current executor while the handler runs, queuing its resumptions on its model's strand (see [`coroutines.md`](coroutines.md)). |
| `OwnerStrand` | `morph::exec` (in `owner_strand.hpp`) | One strand over a morph executor that is itself a morph executor: the owner a framework component's state belongs to. See [owner strands](#owner-strands--ownerstrand). |
| `OwnedState<State>` | `morph::exec::detail` (in `core/detail/owned_state.hpp`) | A component's state behind a `shared_ptr`, and the owner executor every access to it runs on: write inline-or-posted, owner-only read, or a read answered with a `Completion`. What the storage types are built on. See [owned state](#owned-state--ownedstate). |
| `IoLoop` | `morph::exec` (in `io_loop.hpp`) | The I/O loop: a core-cpp `PlatformLoop`, turned by its own thread or by the constructing thread. Owns every `morph::net` socket, `TimeoutScheduler` timer and `NetworkMonitor` probe built on it; see [the I/O loop](#the-io-loop--ioloop). |
| `IoLoopDriver` | `morph::exec` (in `io_loop.hpp`) | Who turns an `IoLoop`: `OwnThread` (its own thread) or `Caller` (the constructing thread); see [the I/O loop](#the-io-loop--ioloop). |

`IExecutor` and the two thread-based concrete executors live in the public
`morph::exec` namespace. `QtExecutor` lives in `morph::qt` (in the separate
`qt/qt_executor.hpp` header) because it depends on Qt; only the GUI/bridge layer
pulls it in. `ModelStrands`, `CoreExecutorOver`, `TaskResumer`, `ModelId`,
`ModelIdHash`, `InlineExecutor`, `OwnerAffinity` and `OwnedState` live in
`morph::exec::detail` because they are implementation details of the morph
model framework, not general-purpose utilities.

## `IExecutor` — the abstract interface

A pure-virtual `post(std::function<void()>)` that schedules a callable for
asynchronous execution. Thread-safe. How a task's exception is handled is left
to the implementation; the header's default wording says an exception "is
silently swallowed unless the implementation documents otherwise", and every
concrete executor here *does* document otherwise — the two thread-based ones
catch and log, `QtExecutor` defers to Qt, `InlineExecutor` lets it reach the
caller of `post()` (see [Failure modes](#failure-modes)).
Apart from `InlineExecutor`, which runs the task inside `post()`, no
implementation lets a task exception escape `post()` (the task has not run yet
when `post()` returns).

An executor is an identity: it is neither copyable nor movable, because it owns
the adapter (`coreExecutor()`) that points back at it. See
[Current executor](#current-executor).

`isSerial()` says whether the executor runs one task at a time, each after the
tasks posted before it. Every executor is serial by default — a strand
(`OwnerStrand`, a `ModelStrands` key), `MainThreadExecutor`, `QtExecutor` —
except `ThreadPoolExecutor`, whose workers run tasks at once, and
`InlineExecutor`, which runs each task on whichever thread posts it. An owner
must be serial: a `Completion` refuses any other (see
[completion.md](completion.md#thread-safety)).

## `ThreadPoolExecutor`

A fixed-size thread pool. The constructor spawns `n` worker threads; each worker
loops, taking tasks from one FIFO queue (see [The queue](#the-queue)). A worker
that finds the queue empty spins briefly before it sleeps on a shared condition
variable (see [Spin before sleep](#spin-before-sleep) and
[Sleeping and waking](#sleeping-and-waking)).

When a worker thread cannot be started, the constructor must stop and join the
ones it already started and let the `std::system_error` reach the caller.

`n` is **clamped to a minimum of 1**. A pool with zero workers would accept
posted tasks that no thread could ever run, so every `post()` would hang forever
and any strands built on it would never drain. Passing `0` therefore yields a usable single-worker pool rather than
a silently dead one; values `≥ 1` spawn exactly that many workers. The pool's
counts have room for 2,097,151 workers, far beyond what a system can start, and
this is not checked.

The destructor signals stop, notifies all workers, and joins every thread. The
workers **drain** the queue before exiting: a worker exits only when it read the
stop flag and then found the queue empty, so workers keep popping and running
already-queued tasks (including a strand's next turn, queued from within a
running task) until the queue is empty. The join therefore blocks until every task
queued before destruction has run. The one thing not covered is a task
`post()`ed concurrently with or after destruction: it races the last worker's
exit and may be silently lost. Exceptions from tasks are caught in the worker
`loop` and logged via
`morph::log::logError` (see [Failure modes](#failure-modes)); they never
propagate out of a worker, so one failing task neither kills its thread nor
aborts sibling tasks.

A task may bring about the destruction of its pool while the thread that posted
it is still inside `post()`. The pool therefore never uses its own state after a
task can run, except to wake a worker, and then the destructor waits for the
poster to finish. Destroying the pool from one of its own tasks is not allowed:
the worker would join itself.

### The queue

`detail::TaskQueue` is a linked list of blocks of 31 slots. Two indices only
ever grow: a post advances the tail index and so claims a slot, a worker
advances the head index and so claims a task.

- Tasks must leave the queue in the order their posts advanced the tail. That is
  one order across all posting threads, and it agrees with the order of the
  posts of each thread. Tasks of one pool still overlap: the order is the order
  in which they are *taken*.
- A task must be run exactly once, or destroyed unrun by the destructor of a
  queue.
- `post()` never waits for room and never fails for lack of it. The queue has no
  bound but memory.
- `post()` must leave the pool as it was when it throws. The only step that can
  fail is the allocation of the next block, about once in 31 posts, and it comes
  before the slot is claimed. `std::bad_alloc` then reaches the caller, and the
  task is destroyed without running. The same holds for the copy of a callable
  into the `std::function`, which the caller makes before the call.
- The memory held must follow the tasks queued: a block is freed as soon as its
  31 tasks have been taken. An empty queue holds one block (about 1.3 KB with
  libstdc++, 2.3 KB with MSVC's larger `std::function`).

**A post is two steps**, `claim()` and `publish()`. From the claim on, the task
counts as queued; from the publish on, it can run. `ThreadPoolExecutor` decides
between the two whether a worker must be woken, while the pool cannot end yet. A
worker that has taken a claimed slot waits for the publish. Only a few
instructions lie between the two, none of which can block or throw, but the
thread can be preempted there. The same is true of the thread that moves an
index to the next block. The wait (`detail::Backoff`) relaxes the CPU first, then
yields, then sleeps 50 us at a time, so that a preempted thread of lower priority
gets the processor. The queue is therefore free of locks but not "lock-free" in
the strict sense: a preempted thread delays the one that needs its slot, and no
other.

**Platform: one processor.** Where every thread shares one processor (a
container limited to one CPU, or Valgrind, which runs one thread at a time), a
thread preempted between two steps keeps every thread that waits for it waiting
until the scheduler runs it again. Every wait in the queue and the pool must
therefore end in a sleep or a block, never in polling and yielding alone: a
scheduler may hand the processor straight back to a thread that yields. For the
same reason no idle worker spins there (see
[Spin before sleep](#spin-before-sleep)). The queue's threaded tests run each
case a second time with all of its threads on one processor, on Windows and
Linux; elsewhere they run only spread over the machine.

**Freeing a block.** A thread may touch a block only after it has advanced an
index over one of the block's slots. A thread that read a block's address and
was then overtaken holds an index that has been passed; its compare-exchange
fails, because indices never repeat, and it never dereferences the address. The
worker that took a block's last slot frees the block, unless it meets a slot
that is still being read. It marks that slot, and the slot's reader continues
from there when it is done. So exactly one thread frees a block, and only after
its last reader; no hazard pointers, epochs or retained blocks are needed. The
publish is a poster's last access to the block and comes before the read of that
slot.

**Memory order.** Advancing and reading the tail index is `seq_cst`, for
[sleeping](#sleeping-and-waking). The rest is release/acquire: a slot's flag
carries its task from the publish to the worker, and the end of a read to the
thread that frees the block. `TaskQueue` uses no fences, so ThreadSanitizer, which
does not model them, checks all of it.

### Spin before sleep

Waking a sleeping worker costs a system call on the poster's side (a futex wake
on Linux) and a scheduler round trip on the worker's. For a task that is cheap
to run, that is most of its cost, and an owner thread that posts to a pool of
sleeping workers spends a large share of its time in the wake call.

`PoolOptions` (the constructor's second argument) lets idle workers wait without
sleeping:

| Option | Default | Meaning |
|---|---|---|
| `spinBeforeSleep` | 25 us | How long one worker spins on an atomic queue counter after the queue empties, before it takes the lock and sleeps. `0` disables spinning: a worker sleeps the moment it finds nothing to do. |
| `maxSpinners` | 1 | How many workers may spin at once; the rest sleep at once. `0` also disables spinning. The pool lowers it to one less than the processors it may run on (below). |
| `afterSpin` | empty | Test seam, called on a worker after its spin ends and while it still counts as spinning. |

A spinning worker reads the queue's two indices and the stop flag, and writes
nothing. A worker spins at most once per task it has run: one that finds nothing
after its spin, or after it was woken, sleeps.

A worker therefore burns at most `spinBeforeSleep` of CPU after each task that
leaves the queue empty, and none while the pool is idle for longer than that.
At most `maxSpinners` workers do it at the same time, so a pool of 64 workers
costs one spinning core.

**Spinners never hold every processor.** A spinning worker keeps its processor
until it finds a task, sees the stop flag, runs out of `spinBeforeSleep`, or the
scheduler preempts it at the end of its time slice (milliseconds, far longer
than a spin). The task it waits for, and the stop flag, come from threads that
need a processor of their own. So a pool must never let as many workers spin as
there are processors it may run on: the limit is the smaller of `maxSpinners`
and one less than that count, and on one processor no worker spins at all,
whatever `spinBeforeSleep` says. A spinner on the only processor would make the
thread that posts the next task, or that destroys the pool, wait out the rest of
the spinner's time slice on every spin.

The count is `detail::usableProcessors()`, read once, when the pool is
constructed:

| Platform | Count |
|---|---|
| Windows | Processors in the process's affinity mask. When the process's threads span several processor groups, the mask is not available and the count is `std::thread::hardware_concurrency()`. |
| Linux | Processors in the constructing thread's affinity (`sched_getaffinity`), which the workers inherit. |
| Elsewhere | `std::thread::hardware_concurrency()`. |

When the count is unknown (0), `maxSpinners` applies unchanged. What the count
does not see: an affinity narrowed after the pool was constructed, a CPU quota
that throttles time rather than processors (a container's `--cpus`), and a tool
that runs one thread at a time on a machine of many (Valgrind). There a spinner
still holds a processor others need, for at most `spinBeforeSleep` per task that
leaves the queue empty; a caller that expects those conditions sets
`spinBeforeSleep` to zero.

Tests: `ThreadPoolExecutor: on one processor no worker spins whatever spin it is
given` (pinned to one processor, Windows and Linux) and `never lets as many
workers spin as there are processors` (on the machine as it is). The cases that need a worker spinning skip themselves where too few
processors are usable.

The spin is bounded by elapsed time (`steady_clock`), never by a count of
iterations, because a CPU relax hint costs about 10 cycles on some CPUs and 140
on others. The hint is `detail::cpuRelax()`: `_mm_pause` on x86 and x64,
`__yield` on ARM64 under MSVC and clang-cl, `yield` on ARM64 under GCC and clang,
nothing elsewhere. It is deliberately not `std::this_thread::yield()`, which is
a system call.

### Sleeping and waking

One 64-bit word, `_counts`, holds how many workers are **idle** (registered to
sleep, nobody has woken them), **woken** (chosen by a waker, not running yet) and
**spinning**. A worker moves from one count to another in one atomic step.

The rule: once every thread has finished the step it is in, an idle worker must
imply that no more tasks are queued than workers are spinning. In other words, a
spinning worker is expected to take one task, and every task beyond that has a
worker coming for it if there is one to wake.

Only three steps can break the rule, and the thread that makes one must check the
rule afterwards and repair it:

| Step | Check after it |
|---|---|
| `post()` claims a slot | Wake an idle worker if the rule is broken. |
| A worker stops being spinning or woken | It takes a task if there is one, then wakes an idle worker if the rule is broken by what is left. |
| A worker registers as idle | It withdraws and goes back to the queue if that is not empty. |

**No wake-up is lost.** Each of the three steps is a `seq_cst`
read-modify-write, and each check reads the counts and the tail index with
`seq_cst` loads. All of these have one order that every thread agrees on. The
last of the breaking steps has a check that comes after all the others, so it
sees the effect of all of them. What can still change during that check only
brings the rule closer to holding: a task is taken, a worker is claimed by a
waker, a worker starts to spin. An outdated value can therefore wake one worker
too many, never one too few. The familiar two-thread case is the first and the
third row: a post that does not see the worker registered as idle has queued its
task before the worker looks at the queue again.

**One worker is woken at a time.** A waker does nothing while a woken worker does
not run yet. That worker will make the second step of the table, so its check
finds what is left and wakes the next worker. A stream of short tasks then costs
one wake per worker that starts, not one per task: without this, one producer
feeding 8 workers spends its time in the wake call, at about one context switch
for every two tasks. A burst of blocking tasks must still get one worker each, as
far as there are workers: each woken worker takes one and wakes the next, whether
or not its own task ever returns.

**The sleep itself** uses a mutex and a condition variable, which nothing else in
the pool uses: a waker adds a permit under `_m` and notifies, and a sleeper
leaves when it has taken a permit. It is not `std::atomic::wait`, which not every
standard library the project supports provides for every deployment target. A
worker that wants to withdraw but finds that wakers have claimed every idle
worker, itself included, takes the permit that is on its way instead.

**`sleepingWorkers()`** is idle plus woken: a worker counts from just before it
waits until it has woken, so a notified worker that does not run yet still counts.

**Stop.** The destructor sets `_stop` and then notifies all under `_m`. A sleeper
reads `_stop` under `_m` before it waits, so it either sees the flag or gets the
notify. A spinner sees the flag within one check, so the join waits at most one
spin period past the drain; the destructor's thread can set the flag while a
worker spins because no spinner holds the last processor.

**Where threads do not exist.** Under single-threaded WebAssembly the header
compiles, and constructing a pool fails as starting any `std::thread` does there.

### What the queue costs

Measured with 1,000,000 empty tasks, or 200,000 tasks of 1 us and 5 us, on a
32-thread x86-64 desktop that was also running other builds. Millions of tasks
per second, median of 5 runs. "Mutex" is the same pool over a `std::queue` behind
one mutex, which wakes a worker for every task that no spinning worker covers.

| Producers x workers, body | Windows (MSVC): mutex | this queue | Linux (clang 19, WSL2): mutex | this queue |
|---|---:|---:|---:|---:|
| 1 x 1, empty | 5.7 | 9.7 | 11.7 | 9.1 |
| 2 x 2, empty | 3.8 | 8.1 | 6.0 | 8.4 |
| 4 x 4, empty | 2.2 | 8.2 | 4.1 | 8.9 |
| 8 x 8, empty | 0.80 | 7.9 | 2.7 | 7.6 |
| 1 x 8, empty | 0.62 | 10.4 | 0.23 | 6.4 |
| 8 x 8, 1 us | 0.76 | 4.5 | 1.8 | 5.1 |
| 1 x 8, 1 us | 0.73 | 4.6 | 0.35 | 5.4 |
| 8 x 8, 5 us | 0.84 | 1.5 | 1.3 | 1.5 |

Voluntary context switches per empty task on Linux: 0.185 (8 x 8) and 0.679
(1 x 8) behind the mutex, under 0.001 and 0.006 with this queue. This count, and
not the time, is what `bench.pool_switches` gates (see
[testing_strategy.md](../testing_strategy.md)).

The queue costs about 0.02 us more per empty task than an uncontended mutex on
Linux (1 x 1). That is the price of the two atomic steps of a post, and it is
paid where nothing contends.

#### Choosing the default spin

The default of 25 us comes from a sweep of `spinBeforeSleep` over {0, 10, 25, 50,
100} us with a pool of 8 workers on a 12-core x86-64 Linux machine (GCC 16,
`-O2`), driving `LocalBackend` with a tiny model from a sleeping owner thread.
The machine was loaded by other builds (load average about 19) and the runs are
2 s each, so wall-clock figures carry large noise; the instruction and CPU-time
columns are stable. "Instructions" counts every user-space instruction of the
process, spin loops included, so it rises with the spin while CPU time falls.
The "before" row is a pool that never spins and notifies on every post. The sweep
was made with a pool over a mutex-protected queue.

| `spinBeforeSleep` | 1 in flight: calls/s | 1 in flight: CPU (user+sys) per call | 64 in flight: calls/s | 64 in flight: instructions per call | 64 in flight: CPU per call | 64 in flight, 16 workers: calls/s | two processes, 8 workers each: calls/s |
|---|---|---|---|---|---|---|---|
| before | 22.4k | 21.4 us | 62.5k | 7.45k | 16.5 us | not run | not run |
| 0 | 20.2k | 22.1 us | 50.4k | 7.60k | 16.9 us | 44.2k | 53.0k and 48.5k |
| 10 us | 53k to 73k | 13.2 us | 215k | 7.94k | 4.4 us | 202k | 228k and 233k |
| 25 us | 59k to 69k | 12.1 us | 203k to 211k | 8.02k | 4.4 us | 216k | 237k and 229k |
| 50 us | 60k to 76k | 10.9 us | 225k | 8.04k | 4.2 us | 202k | 226k and 206k |
| 100 us | 59k to 69k | 10.9 us | 224k | 8.20k | 4.3 us | 208k | 248k and 233k |

Reading it: the whole gain arrives by 10 us and the differences between 10 and
100 us are inside the noise, so the choice is the cheapest value with margin
for a scheduler hiccup on the worker, and for the owner's turnaround between a
reply and its next call, which is a few microseconds to tens of microseconds.
That is 25 us. The oversubscribed rows (16 workers, and two processes on 12
cores) stay on the same plateau because at most one worker per pool spins, so
two pools cost two spinning cores and not one per worker.

Owner-thread view from `perf record` (64 in flight, 8 workers): the share of
the owner thread's own samples spent in the kernel falls from 69% (30.2 of 43.7
points of all samples) to 29% (12.4 of 42.2). What remains is the owner sleeping
until a reply arrives, which belongs to the owner's executor, not to this pool.

What a spin costs when nothing arrives soon: one worker burns up to
`spinBeforeSleep` of CPU after each task that leaves the queue empty. A caller
that posts rarely and cares about power sets `spinBeforeSleep` to zero.

Windows has not been measured. A condition-variable wake there costs at least
as much as a futex wake on Linux, so the spin is expected to help, but the
default is chosen from the Linux numbers.


## `MainThreadExecutor`

A single-thread executor that does **not** spawn its own thread. Tasks posted
from any thread are enqueued and only executed when the owning thread calls
`runFor(timeout)`. Useful in tests or event loops that lack a native dispatcher.

`runFor()` runs queued tasks one by one for up to the given wall-clock
duration. It uses a condition-variable `wait_until` on the deadline, so it does
**not** return early when the queue drains — while time remains it keeps waiting
for newly posted tasks and only returns once the deadline is reached. The
deadline must never wrap: a timeout past the clock's range (such as
`milliseconds::max()`) is a deadline that never arrives, as is every deadline
the framework adds to `now()`, never one already past. If a task
throws, the exception is logged (via `morph::log::logError`: a
`std::exception` as `"[main-thread] callback threw: " + what()`, any other type
as `"[main-thread] callback threw unknown exception"`) and execution continues
with the next task.

Two additional step-oriented primitives sit alongside `runFor()` for callers
that want deterministic, non-blocking control instead of a timed pump:

- **`runOnce()`** dequeues and runs at most one pending task and returns
  immediately — `true` if a task was found and run (regardless of whether it
  threw), `false` if the queue was empty. Unlike `runFor()`, it never waits for
  a task to appear.
- **`drain()`** repeatedly calls the same dequeue-and-invoke step as `runOnce()`
  until the queue is observed empty, then returns — with no wall-clock timeout
  and no wait for externally posted tasks. A task that posts new work while
  running extends the drain (the new task is still in the queue and gets
  consumed before `drain()` returns), but `drain()` never blocks waiting on
  work from another thread the way `runFor()`'s `wait_until` does.

All three share one dequeue-and-invoke step (pop under `_m`, then run outside
the lock with the same `try`/`catch` logging), so the exception
handling and locking discipline described above apply identically to
`runOnce()` and `drain()`.

## `QtExecutor`

An `IExecutor` implementation that marshals tasks onto a Qt event loop. Lives
in `morph::qt` (header `morph/qt/qt_executor.hpp`) and is compiled only when Qt
is available; it is the GUI leg of the executor family and the counterpart the
[bridge](bridge.md) hands to backends as their main-thread executor.

The constructor takes an optional `QObject* context`, defaulting to
`QCoreApplication::instance()`, and makes a receiver `QObject` of its own on
that context's thread. `post()` forwards the callable to
`QMetaObject::invokeMethod(receiver, fn, Qt::QueuedConnection)`. Because the
connection is queued, the task always runs on the thread that owns the
receiver — the context's thread, the application/GUI thread by default —
regardless of which thread called `post()`. `post()` is therefore thread-safe
and returns immediately; the task runs later, once that thread's event loop
processes the queued event. The caller does **not** need to be (or supply) a
`QObject` — only the constructor optionally takes one, to pick the target
thread.

Which thread the receiver lives on:

- Constructed on the context's thread (every owner in this repository), the
  receiver is the context's child, so it moves with the context: tasks posted
  after the context is `moveToThread()`'d run on its new thread.
- Constructed on another thread, the receiver cannot be the context's child (Qt
  makes a child on its parent's thread), so it is moved to the context's thread
  at construction and stays there.
- With a null `context`, there is no receiver and `post()` destroys the task
  without running it.

### Teardown: queued tasks are dropped, and their captures end with the executor

`post()` enqueues and returns. The queued Qt event outlives that call, so
joining the worker pool whose task made the call proves only that the
`post()` **happened** — never that the event was **delivered**.

Rules:

- A task still queued when its `QtExecutor` is destroyed **never runs**.
- Its captures **must** be destroyed before `~QtExecutor` returns, without
  any pump of the event loop. Owners therefore do **not** need to drain the
  event loop before destroying an executor, nor before reusing what its queued
  tasks held: a file a log's queued append kept open can be removed, on
  Windows too, as soon as the executor is gone.
- A capture's destructor that runs during that release may call `post()` on
  the executor being destroyed; the task it posts is destroyed without running
  and reaches no queue.
- A `QtExecutor` may be destroyed inside one of its own tasks. That task
  finishes; the tasks queued behind it are released before the destruction
  returns.

How: `~QtExecutor` deletes the receiver, and deleting a `QObject` removes and
destroys every event still posted to it. The receiver's `QPointer` is cleared
before those events are destroyed, which is what makes a post from a capture's
destructor find no receiver. A context destroyed before its executor (outside
the contract below, but survivable) takes its child receiver with it; the
executor then drops every later post and its destructor has nothing to delete.

Why a receiver and not a list of queued tasks kept under a lock and reached
from each event through a weak reference: Qt already keeps the posted-event list
per receiver and clears it on deletion, so the receiver adds no lock and no
allocation to `post()` — each queued event carries `this` and the callable, and
Qt's posted-event mutex is the only lock on the path. The receiver costs one
`QObject` per executor, made in the constructor.

Why a stale event must not run: wherever one `Completion` is settled from
*inside* another's delivered callback, a caller waiting only on its own
top-level completion can observe "done" while an intermediate post is still
queued; were that stale event delivered after teardown, its body would call
`post()` for the next link against a freed executor — a segfault on ordinary
uninstrumented builds, not merely sanitizer runs.

Dropping is the correct outcome rather than the lesser evil: a chain being
torn down has nobody left to observe its result, and
[`Completion`](completion.md)'s orphan logging already covers a completion
that never resolves.

**Boundary.** The executor is destroyed on the same thread that runs its
context's event loop, which holds for every owner in this repository.
Destroying one from another thread while its loop is mid-delivery needs
external synchronisation, as deleting any `QObject` from a foreign thread does.

Passing a non-default `context` — e.g. a plain `QObject` that has been
`moveToThread()`'d onto a worker `QThread` with its own event loop — lets a
`QtExecutor` dispatch to that worker thread instead of the GUI thread. This is
the standard way to get a `QtExecutor`-compatible `IExecutor` for a non-main
thread: give the worker thread a live `QObject` and construct the executor with
a pointer to it.

Unlike `MainThreadExecutor`, `QtExecutor` needs no explicit `runFor()` drain —
the running Qt event loop *is* the dispatcher. It owns no queue and spawns no
thread, but it is **not** stateless and does have a shutdown concern of its own:
it owns the receiver its tasks are queued on, and a task still queued when the
executor is destroyed is dropped rather than run — see
[Teardown: queued tasks are dropped, and their captures end with the executor](#teardown-queued-tasks-are-dropped-and-their-captures-end-with-the-executor)
above.
The context object is not owned by `QtExecutor`; callers must keep it alive at
least as long as the executor. Qt has no
visibility into `QObject`s *captured inside* the opaque `std::function`: a task
whose captured widget was deleted still runs and will dereference the dangling
pointer. There is **no** per-task implicit cancellation — callers that capture a
`QObject` must guard it themselves (e.g. `QPointer` or a liveness token) (see
[Limitations](#limitations)).

## Strands: `ModelStrands` and `ModelId`

A strand per model instance over any `IExecutor`. Tasks posted with the same
`ModelId` key execute in FIFO order with no overlap, even when the underlying
executor is a thread pool. Tasks with different keys may run concurrently.

`ModelId` is an opaque 64-bit identifier. Zero is reserved and means "not
bound". Non-zero values are assigned by the backend and are stable for the
lifetime of the model. It supports three-way comparison and can be used as an
`unordered_map` key via `ModelIdHash`.

The strands are core-cpp's `core::async::KeyedStrands<ModelId, ModelIdHash>`
(`<core/async/KeyedStrands.hpp>`). What it guarantees, core-cpp specifies and
tests:

- **One strand per key, made when the key gets work and retired when it runs
  out,** under the registry's lock, so a post that races a retirement never
  leaves two strands for one key. Up to 32 retired strands are kept, with their
  pump frames, queue room and map nodes, for the next key that needs one: in the
  steady state a post costs one allocation (the callable) and nothing else. A
  kept strand and a kept map node each still hold the key they last served, so
  up to 64 `ModelId`s outlive their work; a `ModelId` is eight bytes.
- **A pump per strand, a batch per turn.** A strand queues itself on the base
  once however many tasks arrive while it is busy, runs at most
  `StrandOptions::batch` (32) tasks per turn, and hands the base back.
- **A current executor per batch.** A strand states itself with
  `core::async::ExecutorScope` while it runs, so `runningHere(key)` answers
  inside its tasks, and an awaitable that resumes on the current executor
  brings a coroutine back to it (see [`coroutines.md`](coroutines.md)).

What `ModelStrands` adds:

- **The base adapter.** The strands run on the base's `coreExecutor()`, a
  `core::async::IExecutor` over the morph `IExecutor`. A strand hands its base
  one bare coroutine handle per turn, which the adapter posts as a lambda
  holding that handle alone: trivially copyable, so it fits `std::function`'s
  small buffer and a turn costs no allocation. The lambda does not refer to the
  adapter. Using the executor's own adapter, rather than one per `ModelStrands`,
  is what gives the base one identity: a strand's batch runs inside the base's
  scope, and `runningOn(base)` is true inside it.
- **A throw is logged, not propagated.** `post(key, fn)` wraps `fn` in
  `LoggedTask`, which catches what it throws and logs it: `std::exception` as
  `"[strand] task threw: " + what()`, any other type as `"[strand] task threw
  unknown exception"`. The next task for the key runs as usual. A core-cpp strand
  would propagate the throw to whoever resumed its pump, and under MSVC's `cl`
  end the process.
- **`runOnStrand(key, fn)`** runs `fn` at once when the calling thread is inside
  a task of `key`'s strand, posts it there otherwise, and runs it at once when
  the strands are closed. It is how a Task handler's end reaches its strand from
  wherever the handler finished.
- **`drain()`** blocks until nothing is queued or running on any strand,
  including work posted while it waits; not from one of the strands' own tasks,
  which a debug build asserts. The single-threaded WebAssembly build has no
  other thread to finish the work and allows no blocking wait, so there it
  returns at once.
- **`close()`** closes every strand: queued work is dropped, a task running on
  another thread is waited for, and a later `post` is dropped too.
- **`seal()`** refuses the try-forms and keeps running what
  is queued: `trySubmit` and `runOnStrand`'s post are refused, so their
  callers run the work inline, while a plain `post` -- and a coroutine coming
  back through a plain submit -- is still queued until the close.
- **`teardown(stopHandlers, order)`** is the whole sequence: stop the Task
  handlers and seal, in `order`, then `drain()`, then `close()`. Where threads
  exist the order is stop, `drain()`, seal, so a stopped handler still unwinds
  on its strand, and a handler's end that arrives from a socket's loop while
  its instance's tasks drain is queued behind them rather than run inline
  beside one, which would enter the action gate on two threads at once. On
  the single-threaded build it is seal then stop, so a stopped
  handler's resumption is refused and runs inline in the stop, since nothing
  else could run it. Once sealed, a resumption or a handler's end that arrives
  -- between the drain and the close included -- runs inline where it arrives,
  instead of reaching a strand the close would drop.
- **The Task handler's context.** `enroll(key, resumer)` installs a Task
  handler's session and resumer around every coroutine resumed on `key`'s
  strand until `withdraw(key, resumer)`, through the strands' keyed around-task
  hook, which runs a posted callable bare (`RunTask::kind()`). The hook costs
  one load per task while no handler is enrolled.

`ModelStrands` is held by `std::shared_ptr`: a `TaskResumer` shares it, so a
handler suspended past its backend's destruction can still ask whether the
strands are closed.

**Testing per-model ordering without naming `ModelStrands`/`ModelId`.**
`RemoteServer` (see [backend.md](backend.md)) owns its strands internally, but every
task it ever dispatches — the top-level `handle()` post and every strand's turn
alike — funnels through the single `IExecutor` the server was constructed with.
A caller that wants a deterministic, hand-stepped interleaving harness against
`RemoteServer`'s real per-model ordering does not need to touch
`morph::exec::detail::ModelStrands` or `morph::exec::detail::ModelId` at all:
constructing the server against a single-step, test-controlled `IExecutor` (see
`<morph/testing/step_executor.hpp>`'s `morph::testing::StepExecutor`, which states
an `ExecutorScope` around each task as `MainThreadExecutor` does) and driving it one
task at a time is enough — `RemoteServer`'s own wire replies carry the model id
as a plain `uint64_t` (`wire::Envelope::modelId`), so a test never needs the
`ModelId` vocabulary either.

## Lifetime & ownership

`ModelStrands` holds its base `IExecutor` by reference (through the base's
`coreExecutor()`) and does not own it. Two rules follow:

1. **The base `IExecutor` must outlive the strands and keep running tasks until
   `drain()` has returned.** Every strand's turn is posted to it, and `drain()`
   waits for the turns that are queued. A pool destroyed first would drop them,
   and the drain would wait forever.
2. **What the strands posted must still run, or be dropped by the base.** A
   strand's pump that the base runs after the strands were closed finds its
   strand closed and ends. One the base drops unrun (a `MainThreadExecutor`
   destroyed with its queue) leaks that strand's state: close the strands, and
   pump the base, before destroying it.

Destroying the strands, or calling `close()`, drops what is still queued and
waits for a task running on another thread. It does not wait for the task it is
called from: a task may release the last reference to the strands' owner, as a
`RemoteServer`'s may. A backend whose queued work must run tears its strands
down with `teardown()` instead: `~LocalBackend` and `~SynchronousBackendAdapter`
do.

> **Destroy the backend before the base pool it runs on.**

With member declaration order this means the pool must be declared *before*
the backend (members destroy in reverse order), or the two must be torn down
explicitly in that order.

The strand registry is self-cleaning: a key's strand is retired when its queue
runs out, so live strands track the model instances with work, not every model
ever seen. Retired strands kept for reuse are bounded at 32.

## Thread safety

Every executor's `post()` is safe to call from any thread concurrently.

- `ThreadPoolExecutor` posts and takes tasks without a lock
  ([The queue](#the-queue)). Its mutex `_m` and `_cv` are used only to put a
  worker to sleep and to wake one ([Sleeping and waking](#sleeping-and-waking)).
  The FIFO order is a total order across producers; task *execution* is
  concurrent across the `n` workers, so two tasks may overlap.
- `MainThreadExecutor` guards its queue with `_m`. `post()` may be called from
  any thread, but `runFor()` must be called only from the single owning
  ("main") thread; concurrent `runFor()` calls are not supported.
- `ModelStrands`' members are callable from any thread. Its locking is
  core-cpp's: the registry's lock is taken before any strand's own, so a post
  and a retirement for one key are serialised (see `KeyedStrands.hpp`). The
  enrolled-handler table has a mutex of its own, taken by the around-task hook
  only while a handler is enrolled. The net guarantee: tasks with the same
  `ModelId` never overlap; tasks with different keys may run in parallel on the
  base pool.
- `QtExecutor` holds a `QPointer` to the receiver it owns; its
  thread safety is Qt's. `QMetaObject::invokeMethod` with `Qt::QueuedConnection` is
  documented as safe to call from any thread, and the queued event is
  dispatched serially by the event loop of whichever thread owns the receiver
  (the context's, `QCoreApplication`'s thread by default).

## Current executor

Which executor a thread is running a task for is core-cpp's current-executor
context (`core::async::ExecutorScope`, `<core/async/ExecutorContext.hpp>`). Two
things make it usable for morph's executors.

- **`IExecutor::coreExecutor()`** returns the executor as a
  `core::async::IExecutor`: the object an `ExecutorScope` names. Each
  `IExecutor` owns exactly one, built with it, so the identity is the same object
  for the executor's whole life and the same everywhere it is read. This is why
  an `IExecutor` cannot be copied or moved. `ModelStrands` runs its strands on
  the base's `coreExecutor()` for the same reason.
- **`runningOn(executor)`** answers whether the calling thread is inside a task
  of `executor`. It consults every scope in force, innermost first, not only the
  innermost: a strand's batch runs inside the scope of the pool worker that
  drives it, so a task on that strand is still a task of the pool.

Every executor here states a scope around each task it runs, except
`InlineExecutor`:

| Executor | Scope |
|---|---|
| `ThreadPoolExecutor` | Around each task, in the worker loop, inside the `try` so a throwing task ends it too. Per task rather than per worker thread: the scope ends with the task, so a thread never carries the pool's identity into anything it runs later. |
| `MainThreadExecutor` | Around each task in `runTask`, for the same reason. The pumping thread is the caller's, and it runs other code between pumps. |
| `QtExecutor` | Around each delivered task. The queued event holds `this`: it is delivered only while the receiver exists, and the receiver ends with the executor on the thread that delivers the event. |
| `InlineExecutor` | **None.** It runs the task on the posting thread, so whatever scope is in force there already says where the code is running. An inline task inside a pool task is still on the pool; one posted from a thread inside no task is on no executor. Stating a scope would make it claim an identity it does not have. |

Two consequences follow for coroutines (see
[`coroutines.md`](coroutines.md#where-a-coroutine-resumes)). A `co_await` reads
`ResumeTarget::current()`, so a coroutine that is run by hand inside a task of
one of these executors resumes on that executor, not on the awaited
`Completion`'s executor. And a coroutine started with `spawn` runs
inside the adapter's scope, nested inside the executor's, so `runningOn` of the
spawn executor is true in it while `currentExecutor()` names the adapter.

**The rule for components.** A component that owns state asserts
`runningOn(owner)` in debug builds before touching it:

```cpp
assert(morph::exec::runningOn(_owner) && "touched off its owner");
```

`runningOn` has a second overload for an owner that is a core-cpp executor
rather than a morph one — `core::net::EventLoop` states an `ExecutorScope`
naming itself for each turn, so `runningOn(ioLoop.loop())` is true in every
task, timer callback and flow the loop runs, and in the inline body of a
`runAndWait` on a `Caller` loop's driving thread. The components on an `IoLoop`
make that check through `detail::noteOwner(site, owner, onOwner)`
(`core/detail/owner_probe.hpp`): a debug-build assertion, which a test
replaces with a probe that records the site and reads the scope itself. That
probe is how the posted-call tests prove a verb called off the loop ran its
body on it.

## Owner affinity

`runningOn(owner)` is true only inside a task the owner runs. A GUI owner's
thread runs code outside its tasks too — a Qt slot, a QML handler, a test body,
`main()` before the event loop starts — and that code is the owner as well.
`exec::detail::OwnerAffinity` (`core/detail/owner_affinity.hpp`) is the answer
a component that belongs to one executor gives for both:

- It holds the owner, and — when it was constructed on a thread running no
  executor's task (`ExecutorScope::innermost()` null there) — that thread.
- `here()` is `runningOn(owner)`, or "on the constructing thread" when one was
  recorded. A component constructed inside a task (on a strand, on a pool)
  records no thread and is checked by `runningOn` alone.
- `note(site)` is the check each owner-only body makes on entry: it calls
  `detail::noteOwner(site, owner.coreExecutor(), here())`, which asserts in a
  debug build or hands the site to an installed test probe.

Copying an affinity hands a collaborator the same answer: `Bridge` gives its
affinity to its backend (`IBackend::setOwner`) and to every `BridgeHandler`, so
all three check against one owner.

A stated scope cannot replace the recorded thread. `ExecutorScope` nests
strictly per thread, and the objects that own a bridge on a GUI thread are
destroyed in whatever order QML chooses, so a scope opened for one of them
would not be the innermost when it closed. The probe a test installs reads the
scope itself, not `here()`, so a posted-call test still proves its body ran in
an owner **task**, independent of this fallback.

## Owner strands — `OwnerStrand`

A framework component that keeps state — `RemoteServer`'s registry,
`ReconnectCoordinator`'s reconnect sequence — owns one `OwnerStrand` and
touches that state only in its tasks, the way a model's state is touched only
on its `ModelStrands` key. It is one core-cpp `core::async::Strand`
(`StrandReclaim::Never`) over the base executor's `coreExecutor()`, and a
`morph::exec::IExecutor` itself, so a component can hand it out: as a
`Completion`'s callback executor, or to a collaborator that must run on the
same owner (`SyncWorker`, given `ReconnectCoordinator::strand()`).

- **Order.** Tasks run one at a time, in the order they were posted, on the
  base's threads. A task posted by one thread runs after every task that thread
  posted before it.
- **Identity.** Every task runs inside an `ExecutorScope` naming the strand's
  own `coreExecutor()`, stated by the strand's around-task hook. So inside a
  task `runningOn(strand)` is true — and `runningOn(base)` too, since the
  strand's batch runs within the base's scope — and outside every task both are
  false. A coroutine that suspends in a task and resumes on the current
  executor comes back to the strand.
- **Posting.** `post(std::function)` (the `IExecutor` verb) and
  `postTask(callable)`, which holds the callable by value in the strand's one
  allocation for it, with no `std::function` in between. A throw out of a task
  is logged, as on `ModelStrands`.
- **Teardown.** The destructor closes the strand: what is still queued is
  dropped, and a task running on another thread is waited for (from inside one
  of its own tasks the close returns at once and the task finishes). A
  component whose tasks all hold the component (`RemoteServer`) finds nothing
  queued when it closes; one whose tasks do not (`ReconnectCoordinator`) drops
  what it has not started. The base must outlive the strand and keep running
  its tasks until then.

It owns no thread and adds no lock of its own; the queue's lock is core-cpp's.

## Owned state — `OwnedState`

The storage types — `journal::InMemoryActionLog`, `FileActionLog`,
`SessionLog`, the three `offline` queues and `offline::InMemoryReplayLedger`
— are each given an owner executor at construction and keep their state in an
`exec::detail::OwnedState<State>` (`core/detail/owned_state.hpp`): the state
behind a `std::shared_ptr`, and an `OwnerAffinity` for that owner. Three ways in:

| Member | What it does |
|---|---|
| `apply(site, body)` | A write. On the owner (`here()`), runs `body(state)` now. Elsewhere, posts it to the owner and returns; a throw out of the posted body is logged with `site`. |
| `read(site)` | Owner-only access: `note(site)` — asserted in a debug build, or handed to a test's probe — then the state. For a verb that returns data or throws a failure its caller must see. |
| `ask<T>(site, replyExec, body)` | The same verb for a caller off the owner: runs `body(state)` on the owner (now when already there, posted otherwise) and resolves or rejects a `Completion<T>` delivered on `replyExec`. |

The owner is the executor the component is given, not a strand the component
builds over it. A model's posted append and the reply to that action are then
both tasks of the one owner, ordered by its one queue, and the callers already
serial with it — the GUI thread, a `SyncWorker` on a strand over it — use the
synchronous verbs. The owner must run one task at a time; a host whose only
executor is a pool passes an `OwnerStrand` over it.

A posted task holds the state, never the component, so the component may be
destroyed on any thread: what it posted still runs on the owner, and the state
— a file handle, a SQLite connection — is freed with the last task holding it.
The owner must outlive the component and keep running what it posted.

## The I/O loop — `IoLoop`

`IoLoop` owns a `core::net::PlatformLoop`. Who turns it is fixed at construction
by an `IoLoopDriver`:

- **`OwnThread`** (the default): the `IoLoop` starts one thread that runs the
  loop; its destructor stops the loop and joins that thread.
- **`Caller`**: no thread is started. The constructing thread is the loop's and
  turns it — `loop().runOnce()`, `loop().runUntilIdle()`, or a `blockOn()`. A
  terminal application runs this way, so its UI, sockets, timers and bridge
  callbacks share one thread. No other thread may turn it.
- Under single-threaded WebAssembly no thread exists to start, whichever driver
  is asked for: the browser's timer pumps the loop, `driver()` reports what was
  asked for, and both drivers behave alike.

An application constructs one and passes it to every component that does I/O or
keeps time — `morph::net::SocketBackend`, `morph::net::SocketServer`,
`TimeoutScheduler`, `offline::NetworkMonitor` — each of which keeps its state on
the loop and touches it only in the loop's tasks. A component built without a
loop builds a private `OwnThread` one.

| Member | Cross-thread? | What it does |
|---|---|---|
| `IoLoop(driver = OwnThread)` | — | Creates the loop; `OwnThread` also starts its thread, and `Caller` records the constructing thread as the driving one. |
| `driver()` | yes | The `IoLoopDriver` it was built with. |
| `loop()` | returns a reference | The `core::net::EventLoop`, for timers, sockets and flows armed from inside a task of it, and for a `Caller` loop's driving thread to turn it. |
| `post(task)` | yes | Queues `task` for a later turn. A throw out of it is logged and swallowed: one escaping a turn would end the loop's thread. |
| `runAndWait(task)` | yes | Runs `task` on the loop and returns once it has run — inline where `runningHere()` holds, so a task never waits on itself. A throw out of `task` reaches the caller. A task the loop drops unrun ends the wait, and the call returns without `task` having run. Components use it for teardown and for the verbs that must answer (`SocketServer::listen`). |
| `runningHere()` | yes | Whether the caller may touch the loop's state: inside one of the loop's tasks, or — for a `Caller` loop — anywhere on the driving thread, between turns included. Always true under single-threaded WebAssembly. |
| `weak()` | yes | A handle whose `post` is a no-op returning `false` once the loop is gone — for a callback another executor runs, such as a `RemoteServer` reply. |

**It must outlive every component built on it.** Their destructors run their
close on the loop and wait for it. Destroyed on its own thread (a task dropped
the last owner), an `OwnThread` loop cannot join: it stops the loop and detaches,
and the thread's own share of the loop keeps it alive until the turn it is in
ends. Work still queued when a loop is destroyed is dropped, not run.

**`runAndWait` always ends.** The posted task is the only holder of the promise
the caller waits on, so a task the loop destroys unrun breaks it, and the wait
returns instead of hanging. A task that throws is caught on the loop and its
exception rethrown to the waiter, inline or not. A caller that must know the
task ran sets a flag in it, as `SocketBackend`'s synchronous verbs do before
turning a dropped wait into an error.

**A close must not throw.** `~SocketBackend`, `~SocketServer`,
`~TimeoutScheduler` and `~NetworkMonitor` close through `runAndWait`, so a
throw out of the close reaches the destructor, which is `noexcept`: the process
terminates. The close bodies do not throw; the one way out is user code they
reach. `SocketBackend`'s close rejects every pending call, and a continuation
whose callback executor is inline runs inside the close instead of being posted
to its owner; such a continuation must not let an exception escape. Nothing
else in the four closes runs user code: `SocketServer`'s only posts
`RemoteServer::closeConnection` to the server's strand.

**A `Caller` loop.** The driving thread is the loop's between turns, because
nothing else can be running the loop then: core-cpp's
`EventLoop::teardownIsSerialisedWithDispatch()` holds, so the loop's state may be
touched directly. So `runningHere()` holds there, and `runAndWait` and a
component's close run inline instead of waiting for a turn only the waiting
thread could drive. Inline between turns, the body runs inside an
`ExecutorScope` naming the loop, so `runningOn(loop)`, the owner probes
(`detail::noteOwner`) and `Completion::checkOwner` see the loop as the current
executor there, as they would in a task, and agree with `runningHere()`.

Other threads still `post()`, `weak().post()` and `runAndWait()`; what they
queue runs on the driving thread's next turn, and a `runAndWait` from another
thread waits for it.

Three checks guard the one-driving-thread rule, all assertions and so debug
builds only:

- A task posted through `IoLoop::post`, `Weak::post` or `runAndWait` asserts that
  it runs on the thread that constructed the loop. A turn on another thread
  would race every component's state, which `runningHere()` tells the driving
  thread it owns. This check wraps tasks, so it does not catch a foreign turn
  that only fires timers or resumes flows, nor a task posted straight to
  `loop()`.
- core-cpp's own turn entry asserts `teardownIsSerialisedWithDispatch()`, which
  catches a second thread entering a turn while the driving thread is inside
  one. It misses a foreign turn made while the driving thread is idle between
  turns.
- Destroying a `Caller` loop where `runningOn(loop)` holds — inside one of its
  own turns, or in the inline body of a `runAndWait` — is refused: a turn
  would return into a destroyed loop.

The loop and its components are destroyed on the driving thread, outside a
turn: a component's close runs inline, and the loop's own teardown drops
whatever is still queued without running it — and ends the wait of any other
thread blocked in `runAndWait` on it. A synchronous `SocketBackend` verb called
on the driving thread throws, as it does on an `OwnThread` loop's thread: it
would wait for a reply only that thread can deliver. `waitForConnected` called
there answers at once with the current state.

## Failure modes

| Executor | What happens when a task throws |
|---|---|
| `ThreadPoolExecutor` | The worker `loop` catches it. `std::exception` is logged as `"[thread-pool] task threw: " + what()`; any other type is logged as `"[thread-pool] task threw unknown exception"`. The worker keeps looping. |
| `ModelStrands` | `LoggedTask`, around every posted callable, catches it. `std::exception` is logged as `"[strand] task threw: " + what()`; any other type is logged as `"[strand] task threw unknown exception"`. The next task for the key proceeds. |
| `MainThreadExecutor` | `runFor`, `runOnce` and `drain` catch it. `std::exception` is logged as `"[main-thread] callback threw: " + what()`; any other type as `"[main-thread] callback threw unknown exception"`. The pump continues with the next task, and `runOnce()` still returns `true`. |
| `InlineExecutor` | Nothing catches it: the task runs inside `post()`, so the throw reaches the caller of `post()`. |
| `QtExecutor` | No `try`/`catch` of its own. A throwing task propagates into whoever drives the target thread's event loop (`QCoreApplication::exec` by default, or the worker thread's loop for a custom context); Qt's default behaviour is to `std::terminate`. Tasks posted through it must not let exceptions escape. |
| `IoLoop` | A task posted with `post()` or `weak().post()` is caught on the loop and logged as `"[io-loop] task threw: " + what()` (or `"[io-loop] task threw an unknown exception"`); the loop goes on. `runAndWait()` catches it on the loop and rethrows it to the waiter instead, inline or not. |

All logging goes through `morph::log::logError`. The design principle: a task
failure must never kill a worker/strand or abort sibling tasks, but it must also
never be *invisible*. `ThreadPoolExecutor`, `MainThreadExecutor`, `ModelStrands`
and `IoLoop::post` catch `(...)` and so contain every exception type.

## API reference

### `IExecutor`

| Member | Signature | Notes |
|---|---|---|
| `post` | `virtual void post(std::function<void()> task) = 0` | Thread-safe. Task runs after the call returns. Per-implementation exception handling (both concrete executors log; see Failure modes). |
| `isSerial` | `[[nodiscard]] virtual bool isSerial() const noexcept` | Whether tasks run one at a time, in post order. Default `true`; `ThreadPoolExecutor` and `InlineExecutor` return `false`. What a `Completion`'s owner must be. |
| `coreExecutor` | `[[nodiscard]] core::async::IExecutor& coreExecutor() noexcept` | This executor as a core-cpp executor: the identity an `ExecutorScope` names. The same object for the executor's whole life. |
| copy, move | deleted | The core-cpp adapter it owns points back at it. |
| dtor | `virtual ~IExecutor() = default` | |

### `runningOn` (`morph::exec`)

| Member | Signature | Notes |
|---|---|---|
| `runningOn` | `[[nodiscard]] bool runningOn(IExecutor& executor) noexcept` | Whether the calling thread is inside a task of `executor`, at any depth and through any number of nested scopes. True inside a task posted to `InlineExecutor` from a task of `executor`. |

### `OwnerStrand : IExecutor` (`morph::exec`)

| Member | Signature | Notes |
|---|---|---|
| ctor | `explicit OwnerStrand(IExecutor& base)` | A strand over `base`, which must outlive it and keep running tasks. Non-copyable, non-movable. |
| dtor | `~OwnerStrand() override` | Closes: queued tasks dropped, a task running elsewhere waited for. |
| `post` | `void post(std::function<void()> task) override` | Queues `task` after everything posted before it. Callable from any thread. |
| `postTask` | `template <typename F> void postTask(F&& task)` | The same, holding `task` by value; move-only callables are fine. |
| `runningHere` | `[[nodiscard]] bool runningHere() const noexcept` | Whether the caller is inside one of its tasks. |
| `idle` | `[[nodiscard]] bool idle() const` | Nothing queued or running; racy where other threads post. |
| `seal`, `close` | `void seal()`, `void close()` | core-cpp's teardown steps: `seal` refuses the try-forms and keeps running what is queued; `close` drops what is queued. Idempotent. |

### `ThreadPoolExecutor : IExecutor`

| Member | Signature | Notes |
|---|---|---|
| ctor | `explicit ThreadPoolExecutor(std::size_t n, PoolOptions options = {})` | Spawns `max(n, 1)` worker threads. `n == 0` is clamped to 1 (a zero-worker pool would hang every task). `options` sets how idle workers wait (see [Spin before sleep](#spin-before-sleep)). |
| dtor | `~ThreadPoolExecutor() override` | Signals stop, then joins all workers, which drain the queue (run every already-queued task) before exiting. Tasks posted concurrently with or after destruction may be lost. |
| `post` | `void post(std::function<void()> task) override` | Enqueues to FIFO; wakes one worker only when one is asleep, none is waking up already, and more tasks are queued than workers are spinning. Thread-safe. Throws `std::bad_alloc` when the queue cannot grow: the task is destroyed unrun and the pool is as it was. Each task runs inside a scope naming this pool; exceptions are caught and logged in the worker loop. |
| `isSerial` | `bool isSerial() const noexcept override` | `false`: the workers run tasks at once. |
| `sleepingWorkers` | `std::size_t sleepingWorkers() const` | Workers asleep on the condition variable, a notified one included until it runs. For tests. |

### `MainThreadExecutor : IExecutor`

| Member | Signature | Notes |
|---|---|---|
| `post` | `void post(std::function<void()> task) override` | Enqueues; notifies waiters. Thread-safe. Not executed until `runFor()`/`runOnce()`/`drain()`, each of which runs a task inside a scope naming this executor. |
| `runFor` | `void runFor(std::chrono::milliseconds timeout)` | Runs tasks until the `timeout` deadline (blocks for new tasks while time remains; does not return early on an empty queue). Must be called from the owning thread. A throwing task is logged and skipped. |
| `runOnce` | `bool runOnce()` | Dequeues and runs at most one pending task; returns immediately, never blocks. Returns `true` if a task ran, `false` if the queue was empty. Must be called from the owning thread. |
| `drain` | `void drain()` | Runs tasks until the queue is empty; no wall-clock timeout, does not wait for externally posted tasks. Must be called from the owning thread. |

### `QtExecutor : IExecutor` (`morph::qt`)

| Member | Signature | Notes |
|---|---|---|
| ctor | `explicit QtExecutor(QObject* context = QCoreApplication::instance())` | Makes the receiver tasks are queued on: `context`'s child when constructed on `context`'s thread, else an unparented object moved to `context`'s thread. Defaults to the application instance (GUI thread). With a null `context` there is no receiver and `post()` drops every task. |
| dtor | `~QtExecutor() override` | Deletes the receiver: every still-queued task is destroyed, unrun, before the destructor returns. |
| `post` | `void post(std::function<void()> fn) override` | Posts `fn` to the receiver via `QMetaObject::invokeMethod(receiver, ..., Qt::QueuedConnection)`; runs on whichever thread owns the receiver at dispatch time, inside a scope naming this executor. Thread-safe; returns immediately. |

### `ModelId` (`morph::exec::detail`)

| Member | Signature | Notes |
|---|---|---|
| `v` | `uint64_t v{0}` | Raw id. 0 = unbound. |
| `operator<=>` | `auto operator<=>(const ModelId&) const = default` | Three-way comparison. |

### `ModelIdHash`

| Member | Signature | Notes |
|---|---|---|
| `operator()` | `std::size_t operator()(ModelId mid) const noexcept` | Hashes `mid.v`. |

### `ModelStrands` (`morph::exec::detail`)

| Member | Signature | Notes |
|---|---|---|
| ctor | `explicit ModelStrands(IExecutor& base, core::async::StrandOptions options = {})` | Strands over `base`. `options.aroundTask` must be unset. |
| dtor | `~ModelStrands()` | Closes the strands: drops what is queued, waits for a task running on another thread. |
| `post` | `template <typename F> void post(ModelId key, F&& task)` | Queues on `key`'s strand. FIFO per key, concurrent across keys. Thread-safe. One allocation; the throw is logged. Dropped once closed. |
| `runOnStrand` | `template <typename F> void runOnStrand(ModelId key, F task)` | Runs here on `key`'s strand, posts off it, runs here once closed. |
| `trySubmit` | `bool trySubmit(ModelId key, std::coroutine_handle<> handle)` / `bool trySubmit(ModelId key, core::async::ParkedWork& work)` | Queues a resumption unless sealed or closed; the `ParkedWork` form keeps the work's claim. |
| `runningHere` / `runningAnyHere` | `bool runningHere(ModelId key) const noexcept` / `bool runningAnyHere() const noexcept` | Whether the calling thread is inside a task of `key`'s strand / of any. |
| `idle` | `bool idle() const` | Nothing queued or running. |
| `drain` | `void drain()` | Blocks until idle, where threads exist. Not from a task of these strands. |
| `close` | `void close()` | As the destructor. Idempotent. |
| `seal` | `void seal()` | Refuses `trySubmit` and `runOnStrand`'s post; queued work still runs, and `post` is still admitted. Idempotent. |
| `teardown` | `template <typename Stop> void teardown(Stop&& stopHandlers, TeardownOrder order = buildTeardownOrder)` | Stop and seal in `order`, then `drain`, then `close`. |
| `enroll` / `withdraw` | `void enroll(ModelId key, const std::shared_ptr<TaskResumer>&)` / `void withdraw(ModelId key, const TaskResumer*)` | Install / remove a Task handler's session and resumer around the coroutines resumed on `key`'s strand. |

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| Task signature | `std::function<void()>` | Simple, universal. Every executor accepts the same callable type. No return value, no cancellation. |
| Exception handling | **Caught and logged, never propagated out of a worker/strand** | A task failure must not crash unrelated tasks *or* vanish. `ThreadPoolExecutor`, `MainThreadExecutor` and `ModelStrands` catch `(...)` and log via `morph::log::logError`. See [Failure modes](#failure-modes). |
| ThreadPoolExecutor drain-on-dtor | **Drain the queue, then join** | Workers run every already-queued task before exiting, so a strand's queued turn still runs, and finds its strand closed, as long as the pool outlives the strands. There is no public `waitIdle`/graceful-shutdown API; tasks posted after destruction begins may be lost, so the caller must still synchronise teardown order externally. |
| ThreadPoolExecutor's queue | **Blocks of slots claimed by index, no lock** | Behind one mutex, workers that lose the race for it park in the kernel about once per short task, and the pool gets slower as workers are added. Taking several tasks per lock does not help and lets a queued task wait behind a blocked one; spinning on the lock removes the parking but not the contention. A bounded ring would be simpler, but `post()` must not block or fail when it is full. |
| Waking one worker at a time | **The woken worker wakes the next** | A wake costs the poster a system call. One per task is more than a short task is worth, and the woken worker mostly finds nothing. |
| MainThreadExecutor's `runFor` | **Wall-clock deadline** | Lets the caller batch-process tasks without spinning. The condition-variable wait avoids busy-waiting. |
| MainThreadExecutor's `runOnce`/`drain` | **Thin wrappers sharing `runFor`'s dequeue-and-invoke step** | `runOnce()` steps exactly one task without blocking; `drain()` loops `runOnce()` until the queue is empty. Neither waits on new tasks from other threads, unlike `runFor()`'s deadline-scoped wait — this gives event-loop integrations and tests deterministic, non-blocking single-step control beside `runFor()`'s timed pump. |
| ModelId zero | **Reserved — "not bound"** | A natural sentinel for optional/uninitialised model handles. |
| The strand | **core-cpp's `KeyedStrands`**, not morph's own | The other Contour Terminal projects share core-cpp's `Strand` and `KeyedStrands`, and core-cpp's own race tests cover them (a post racing the drain, a recycled strand under the wrong key); morph keeps only what is morph's: the adapter, the throw policy and the Task handler's context. |
| `ModelStrands` in `detail` | **Not a general-purpose utility** | Exists only for the morph model framework's per-model serialisation. The `ModelId` key is specific to model instances. |
| Closing drops, `drain` waits | **Seal, drain, close, in `teardown`** | core-cpp's strands drop queued work when closed, so that a strand can be destroyed from one of its own tasks. A backend whose queued work must run seals first, so that nothing arriving after the drain is queued only to be dropped, and drains before it closes. |
| No `std::future` / return value | **Fire-and-forget only** | Executors schedule side-effect tasks. Callers that need results use shared state or futures externally. |
| No `std::executor` conformance | **Custom interface, not `std::executor`** | C++26 `std::executor` is not yet widely available. This is a minimal in-house abstraction. |
| `QtExecutor` via `invokeMethod`, not a `QObject` subclass | **Near-stateless free-standing `IExecutor`, target configurable via ctor** | Uses `QMetaObject::invokeMethod(context, fn, Qt::QueuedConnection)`, so callers need no custom `QObject`, event type, or slot — they only optionally supply a `QObject*` to pick the target thread. Defaults to `QCoreApplication::instance()`, the GUI thread most callers want. Keeps the type a drop-in `IExecutor` holding one receiver `QObject` of its own, with Qt's event loop as the sole dispatcher; deleting the receiver is what drops, and destroys, the tasks still queued. |
| `QtExecutor` in a separate `morph::qt` header | **Isolate the Qt dependency** | The core executor family (`executor.hpp`, `strand.hpp`) stays Qt-free; only the GUI/bridge layer includes `qt/qt_executor.hpp`. Backends depend on `IExecutor`, never on Qt. |

## Limitations

These are known gaps — accepted trade-offs, not bugs:

- **Unbounded queues / no backpressure.** `ThreadPoolExecutor`, `MainThreadExecutor`,
  and each strand's queue are all unbounded. A producer that
  outruns consumption grows memory without limit; `post()` never blocks or
  rejects. There is no bounded-queue option, no high-water mark, and no way for a
  caller to learn the queue is backing up.
- **No cancellation.** Once posted, a task cannot be cancelled or removed. The
  signature is fire-and-forget `std::function<void()>` with no token, handle, or
  future. There is no implicit cancellation either: by default `QtExecutor`
  posts against `QCoreApplication::instance()`, so Qt drops a queued invocation
  only at application shutdown (or, for a custom `context`, when that object or
  its thread is destroyed) — never because a `QObject` captured *inside* the
  callable was deleted. Such a task still runs against the dangling capture.
  Callers must guard their own captures.
- **No graceful drain / `waitIdle` on `ThreadPoolExecutor`.** The destructor
  drains already-queued tasks but there is no method to wait until the queue is
  empty, to flush pending work before shutdown, or to reject work posted during
  shutdown (such a task may be lost). Callers who need to coordinate around
  in-flight work must synchronise externally. (`ModelStrands::drain` waits for
  the strands, but it relies on the base pool still running their turns.)

## Lifetime annotations

`ModelStrands`' and `CoreExecutorOver`'s constructors mark their
`IExecutor& base` `MORPH_LIFETIMEBOUND` (`morph/attributes.hpp`), so Clang
diagnoses a call site that hands one a base executor which does not outlive it —
the hang described above, caught at compile time instead of at teardown. See [concurrency_and_lifetimes.md](../concurrency_and_lifetimes.md#morph_lifetimebound--the-must-outlive-rules-told-to-the-compiler).

## Cross-references

- [`completion.md`](completion.md) — `Completion<T>` marshals its `.then` /
  `.onError` callbacks through an `IExecutor`; the executor is *how* async
  results land on the right thread.
- [`error_handling.md`](../error_handling.md) — the framework-wide
  error-propagation story that the per-task logging here plugs into (also
  summarised under *Error propagation* in [ARCHITECTURE.md](../../ARCHITECTURE.md)).
- [`concurrency_and_lifetimes.md`](../concurrency_and_lifetimes.md) — the
  broader threading and teardown-ordering model; the "destroy the backend before
  the base pool" rule above is a concrete instance of it (see also *Thread
  safety* in [ARCHITECTURE.md](../../ARCHITECTURE.md)).
- [`bridge.md`](bridge.md) — the bridge wires backends to a GUI executor and a
  strand-backed dispatcher; it is the primary consumer of these types.
