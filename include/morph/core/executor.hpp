// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <core/async/ExecutorContext.hpp>
#include <core/async/IExecutor.hpp>
#include <core/async/ParkedWork.hpp>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <morph/export.hpp>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include "../attributes.hpp"
#include "detail/saturating_deadline.hpp"
#include "detail/task_queue.hpp"
#include "logger.hpp"
#include "profiler.hpp"

#ifdef _WIN32
// The two calls the pool needs, declared with the SDK's own signatures rather than through <Windows.h>, which this
// header must not pull into everything that includes it. A file that includes both sees one function each.
extern "C" {
__declspec(dllimport) void* __stdcall GetCurrentProcess();
#ifdef _WIN64
__declspec(dllimport) int __stdcall GetProcessAffinityMask(void* process, unsigned long long* processMask,
                                                           unsigned long long* systemMask);
#else
__declspec(dllimport) int __stdcall GetProcessAffinityMask(void* process, unsigned long* processMask,
                                                           unsigned long* systemMask);
#endif
}
#elif defined(__linux__)  // NOLINT(readability-use-concise-preprocessor-directives): no C++23 `#elifdef`
#include <sched.h>
#endif

namespace morph::exec {

struct IExecutor;

namespace detail {

/// @brief How many processors the threads that the caller starts may run on.
///
/// On Windows the count of the process's affinity mask, and on Linux the count of the calling thread's, which the
/// threads it starts inherit. Elsewhere, or when the system cannot say (a Windows process whose threads span several
/// processor groups), `std::thread::hardware_concurrency()`, which counts the machine and not the caller's share of
/// it. A limit that only throttles CPU time, such as a container's CPU quota, is not seen.
/// @return The number of processors, or 0 when it is unknown.
[[nodiscard]] inline std::size_t usableProcessors() noexcept {
#ifdef _WIN32
#ifdef _WIN64
    unsigned long long process = 0;
    unsigned long long system = 0;
#else
    unsigned long process = 0;
    unsigned long system = 0;
#endif
    if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) != 0 && process != 0) {
        return static_cast<std::size_t>(std::popcount(process));
    }
#elif defined(__linux__) && defined(CPU_COUNT)
    cpu_set_t set{};
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        return static_cast<std::size_t>(CPU_COUNT(&set));
    }
#endif
    return std::thread::hardware_concurrency();
}

/// @brief A `core::async::IExecutor` over a morph executor: how a core-cpp
///        strand's pump, and an `ExecutorScope`, reach a thread pool, a
///        main-thread pump or Qt.
///
/// Every `morph::exec::IExecutor` owns exactly one (`IExecutor::coreExecutor`),
/// so an executor has one core-cpp identity for its whole life.
///
/// A strand hands its base one bare coroutine handle per turn, which this
/// posts as a lambda holding nothing else: trivially copyable, so it fits a
/// `std::function`'s small buffer and a turn costs no allocation. The lambda
/// does not refer to this object, so it may be destroyed while a pump it
/// posted is still queued: the pump finds its strand closed and ends.
class CoreExecutorOver final : public ::core::async::IExecutor {
public:
    /// @param executor Where every resumption is posted. Borrowed: it must
    ///        outlive every strand over this object and run what it queued.
    explicit CoreExecutorOver(::morph::exec::IExecutor& executor MORPH_LIFETIMEBOUND) : _executor{&executor} {}

    using ::core::async::IExecutor::submit;

    /// @brief Posts @p handle's resumption.
    /// @param handle The coroutine to resume; borrowed.
    void submit(std::coroutine_handle<> handle) override;

    /// @brief Posts @p work's resumption. An executor that drops the task
    ///        unrun releases its claim, which frees a chain nobody owns.
    /// @param work The coroutine to resume, and its claim.
    void submit(::core::async::ParkedWork work) override;

private:
    ::morph::exec::IExecutor* _executor;
};

}  // namespace detail

/// @brief Abstract executor interface.
///
/// Concrete implementations decide *where* and *when* posted tasks run
/// (thread pool, main thread, Qt event loop, …).
///
/// An executor is an identity, so it is neither copyable nor movable: it owns
/// the core-cpp adapter (`coreExecutor()`) that holds a pointer back to it.
struct IExecutor {
    IExecutor() = default;
    IExecutor(const IExecutor&) = delete;
    IExecutor& operator=(const IExecutor&) = delete;
    IExecutor(IExecutor&&) = delete;
    IExecutor& operator=(IExecutor&&) = delete;
    virtual ~IExecutor() = default;

    /// @brief Schedules @p task for asynchronous execution.
    ///
    /// Thread-safe. The task is invoked at some point after this call returns.
    /// Any exception thrown by the task is silently swallowed unless the
    /// implementation documents otherwise.
    /// @param task Callable to execute.
    virtual void post(std::function<void()> task) = 0;

    /// @brief Whether this executor runs one task at a time, each after the
    ///        tasks posted before it: a strand, a GUI loop, a pumped
    ///        `MainThreadExecutor`.
    ///
    /// What an owner must be: a component whose state is touched only in its
    /// owner's tasks needs those tasks never to overlap. A pool runs several
    /// at once, and the inline executor runs each wherever it is posted from.
    /// @return `true` unless an override says otherwise.
    [[nodiscard]] virtual bool isSerial() const noexcept { return true; }

    /// @brief This executor as a core-cpp executor: the identity an
    ///        `core::async::ExecutorScope` names.
    /// @return The adapter that posts every resumption through `post()`. The
    ///         same object for the executor's whole life.
    [[nodiscard]] ::core::async::IExecutor& coreExecutor() noexcept { return _core; }

private:
    // Stores only a pointer to this object, so constructing it from `*this`
    // before this object is complete is sound.
    detail::CoreExecutorOver _core{*this};
};

inline void detail::CoreExecutorOver::submit(std::coroutine_handle<> handle) {
    _executor->post([handle] { handle.resume(); });
}

inline void detail::CoreExecutorOver::submit(::core::async::ParkedWork work) {
    _executor->post([work] {
        work.abandon.disarm();
        work.resume.resume();
    });
}

/// @brief Whether the calling thread is inside a task of @p executor.
///
/// True inside a task that @p executor's own worker is running, and inside
/// anything that task calls synchronously, including a task posted to
/// `detail::inlineExecutor()`, which states no scope of its own. Every scope in
/// force is consulted, not only the innermost: a strand's batch runs inside the
/// scope of the pool worker that drives it, and a task on that strand is still
/// a task of the pool.
///
/// Cheap enough for a debug-build assertion: a walk over the calling thread's
/// scope chain, which is a few entries deep.
/// @param executor The executor asked about.
/// @return True while a task of @p executor is running on the calling thread.
[[nodiscard]] inline bool runningOn(IExecutor& executor) noexcept {
    auto const* const identity = &executor.coreExecutor();
    return ::core::async::ExecutorScope::anyInForce(
        [identity](::core::async::ExecutorScope const& scope) { return &scope.executor() == identity; });
}

/// @brief Whether the calling thread is inside a task of the core-cpp
///        executor @p executor: a `core::net::EventLoop`'s turn, a core-cpp
///        strand's batch, or anything else that states an `ExecutorScope`.
///
/// The same walk as the overload above, for an owner that is a core-cpp
/// executor rather than a morph one — `IoLoop::loop()` is the one morph hands
/// out.
/// @param executor The executor asked about.
/// @return True while a task of @p executor is running on the calling thread.
[[nodiscard]] inline bool runningOn(::core::async::IExecutor const& executor) noexcept {
    return ::core::async::ExecutorScope::anyInForce(
        [&executor](::core::async::ExecutorScope const& scope) { return &scope.executor() == &executor; });
}

/// @brief How a `ThreadPoolExecutor`'s idle workers wait for work.
///
/// A worker whose queue is empty may spin on an atomic for a short time before
/// it sleeps on the condition variable. A task posted during the spin is taken
/// with no system call on either side: the poster does not notify, and the
/// worker never slept.
///
/// A pool never lets as many workers spin as there are processors it may run
/// on (`detail::usableProcessors()`, read when the pool is constructed): one
/// processor is always left to the threads that post and to the one that
/// destroys the pool. On one processor no worker spins at all, since a spinner
/// would hold the only processor until the scheduler preempts it, and the task
/// it waits for cannot be posted meanwhile.
struct PoolOptions {
    /// How long one worker spins after the queue empties, before it sleeps.
    /// Zero disables spinning: a worker sleeps the moment it finds nothing to
    /// do, which is the right choice for a battery-sensitive application. A
    /// worker burns at most this much CPU after each task that leaves the queue
    /// empty, and none while the pool is idle.
    std::chrono::microseconds spinBeforeSleep{25};

    /// How many workers may spin at once. The others sleep at once, so a pool
    /// of many workers costs one spinning core, not all of them. Zero also
    /// disables spinning. The pool lowers it to one less than the processors
    /// it may run on.
    std::size_t maxSpinners = 1;

    /// Test seam: called on a worker after its spin ends and while it still
    /// counts as spinning, the window in which a `post()` expects that worker
    /// to take the task and does not notify. Leave empty outside tests.
    std::function<void()> afterSpin;
};

/// @brief Multi-threaded executor backed by a fixed-size thread pool.
///
/// Tasks are placed in an unbounded FIFO queue (`detail::TaskQueue`) and
/// consumed by worker threads. Exceptions thrown by tasks are caught and logged
/// via `morph::log` (they do not propagate out of the worker or abort sibling
/// tasks). The destructor blocks until all worker threads have exited.
///
/// Posting and taking a task use no lock. An idle worker spins briefly before
/// it sleeps (see `PoolOptions`), and `post()` wakes a sleeping worker only
/// when more tasks are queued than workers are spinning. Workers are woken one
/// at a time: the next wake waits until the last woken worker runs, and that
/// worker wakes the next one itself if tasks are left. So a stream of short
/// tasks costs one wake per worker start-up rather than one per task, and
/// blocking tasks posted together still get a worker each.
///
/// @par Why no wake-up is lost
/// A worker is *idle* once it has registered to sleep and nobody has woken it,
/// and *woken* from then until it runs. The rule: once every thread has
/// finished the step it is in, an idle worker implies that no more tasks are
/// queued than workers are spinning. Only three steps can break it: a post
/// claims a place in the queue, a worker stops being spinning or woken, a
/// worker registers as idle. Each is a `seq_cst` read-modify-write, and the
/// thread that made it then checks the rule with `seq_cst` loads and repairs
/// it: `post()` and the worker that left its spin or its sleep wake an idle
/// worker, and the one that registered as idle goes back to the queue when that
/// is not empty. In the single order of those operations one breaking step is
/// the last, and its check sees the effect of them all. What can still change
/// during that check (a task taken, a worker claimed by a waker, a worker
/// starting to spin) only brings the rule closer to holding, so an outdated
/// value wakes one worker too many and never one too few. A check that finds a
/// worker woken already leaves the rest to it: that worker has a breaking step,
/// and so a check, still to come.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ThreadPoolExecutor : public IExecutor {
public:
    /// @brief Constructs the pool with @p n worker threads.
    ///
    /// @p n is clamped to a minimum of 1: a pool with zero workers would accept
    /// posted tasks that could never run (every `post()` would hang forever), so
    /// `ThreadPoolExecutor(0)` yields a usable single-worker pool rather than a
    /// silently dead one.
    ///
    /// When a thread cannot be started, the ones already running are stopped and
    /// joined, and the `std::system_error` reaches the caller.
    /// @param n Number of threads to spawn. Values below 1 are clamped to 1.
    /// @param options How idle workers wait; see `PoolOptions`.
    explicit ThreadPoolExecutor(std::size_t n, PoolOptions options = {})
        : _options{std::move(options)}, _maxSpinners{spinnersAllowed(_options, detail::usableProcessors())} {
        std::size_t const workers = n == 0 ? 1 : n;
        try {
            for (std::size_t i = 0; i < workers; ++i) {
                _workers.emplace_back([this] { loop(); });
            }
        } catch (...) {
            // The destructor of a half-made pool does not run, and destroying a joinable thread ends the process.
            stopWorkers();
            throw;
        }
    }

    /// @brief Signals all workers to stop and joins them.
    ///
    /// Workers drain the queue before exiting: after `_stop` is set they keep
    /// popping and running already-queued tasks and only return once the queue is
    /// empty, so the join blocks until every task queued before destruction has
    /// run. A spinning worker sees the stop flag within one spin check, so the
    /// join waits at most one spin period beyond the drain. A `post()` whose
    /// task has run is waited for, so a task may bring about the pool's
    /// destruction while the thread that posted it is still inside `post()`.
    /// Tasks `post()`ed concurrently with or after destruction race this and may
    /// be silently lost.
    ~ThreadPoolExecutor() override {
        stopWorkers();
        // A poster that wakes a worker counts itself before it publishes its
        // task, and that task has run: the count stays above zero until the
        // poster is done with `_m` and `_cv`.
        detail::Backoff backoff;
        while (_waking.load(std::memory_order_acquire) != 0) {
            backoff.snooze();
        }
    }

    /// @brief Enqueues @p task for execution on one of the pool threads.
    ///
    /// Never waits for room: the queue is unbounded. Wakes a worker only when
    /// one is asleep, none has been woken that does not run yet, and more tasks
    /// are queued than workers are spinning.
    ///
    /// When the queue cannot allocate, the `std::bad_alloc` reaches the caller,
    /// @p task is destroyed without running, and the pool is as it was.
    /// @param task Callable to execute. Thread-safe.
    void post(std::function<void()> task) override {
        auto const place = _queue.claim();
        if (!claimIdleWorker()) {
            // Nothing of the pool is touched after the publish: the task can
            // run at once, and end with the pool's destruction.
            detail::TaskQueue::publish(place, task);
            return;
        }
        // Published before the wake, so that the woken worker finds the task;
        // counted before the publish, so that the destructor waits for the wake.
        _waking.fetch_add(1, std::memory_order_relaxed);
        detail::TaskQueue::publish(place, task);
        wake();
        _waking.fetch_sub(1, std::memory_order_release);
    }

    /// @brief Not serial: the workers run tasks at once.
    /// @return `false`.
    [[nodiscard]] bool isSerial() const noexcept override { return false; }

    /// @brief How many workers are asleep on the condition variable.
    ///
    /// A worker counts from just before it waits until it has woken, so a worker
    /// that was notified and has not yet run still counts. Meant for tests.
    /// @return The number of sleeping workers at the moment of the call.
    [[nodiscard]] std::size_t sleepingWorkers() const {
        auto const counts = _counts.load(std::memory_order_seq_cst);
        return idleIn(counts) + wokenIn(counts);
    }

private:
    // Tells every started worker to end once the queue is empty, and joins it.
    void stopWorkers() {
        _stop.store(true, std::memory_order_seq_cst);
        {
            // Under the lock, so that no worker is between reading `_stop` and waiting.
            std::scoped_lock const lock{_m};
            _cv.notify_all();
        }
        for (auto& worker : _workers) {
            worker.join();
        }
    }

    // What the workers that run no task are doing, in one word so that a worker
    // moves from one count to another in one step: idle (registered to sleep,
    // not woken), woken (chosen by a waker, not running yet), spinning.
    static constexpr unsigned kCountBits = 21;
    static constexpr std::uint64_t kCountMask = (std::uint64_t{1} << kCountBits) - 1;
    static constexpr std::uint64_t kIdle = 1;
    static constexpr std::uint64_t kWoken = kIdle << kCountBits;
    static constexpr std::uint64_t kSpinning = kWoken << kCountBits;

    static constexpr std::size_t idleIn(std::uint64_t counts) noexcept { return detail::toSize(counts & kCountMask); }
    static constexpr std::size_t wokenIn(std::uint64_t counts) noexcept {
        return detail::toSize((counts / kWoken) & kCountMask);
    }
    static constexpr std::size_t spinningIn(std::uint64_t counts) noexcept {
        return detail::toSize(counts / kSpinning);
    }

    // Turns one idle worker into a woken one if the tasks queued need it; the
    // caller must then wake() it. Costs one load while no worker is idle.
    bool claimIdleWorker() noexcept {
        auto counts = _counts.load(std::memory_order_seq_cst);
        while (idleIn(counts) > 0 && wokenIn(counts) == 0 && _queue.size() > spinningIn(counts)) {
            if (_counts.compare_exchange_weak(counts, counts - kIdle + kWoken, std::memory_order_seq_cst)) {
                return true;
            }
        }
        return false;
    }

    // Lets one worker out of sleep(): the one claimIdleWorker() has claimed.
    void wake() noexcept {
        {
            std::scoped_lock const lock{_m};
            ++_permits;
        }
        _cv.notify_one();
    }

    // How many workers may spin at once on @p processors processors (0: unknown). Fewer than the processors, so that
    // a thread that posts or destroys the pool always finds one that no spinner holds: a spinner keeps its processor
    // until the scheduler preempts it, a whole time slice, while the task it waits for cannot be posted.
    static std::size_t spinnersAllowed(PoolOptions const& options, std::size_t processors) noexcept {
        if (options.spinBeforeSleep.count() <= 0) {
            return 0;
        }
        // Parenthesised so that <Windows.h>'s min macro, when a consumer includes it first, does not expand here.
        return processors == 0 ? options.maxSpinners : (std::min)(options.maxSpinners, processors - 1);
    }

    // Counts the caller as spinning, unless enough workers are.
    bool beginSpin() noexcept {
        if (_maxSpinners == 0) {
            return false;
        }
        auto counts = _counts.load(std::memory_order_relaxed);
        while (spinningIn(counts) < _maxSpinners) {
            if (_counts.compare_exchange_weak(counts, counts + kSpinning, std::memory_order_seq_cst)) {
                return true;
            }
        }
        return false;
    }

    // Spins until work or stop appears, or `spinBeforeSleep` has elapsed.
    void spin() const {
        auto const deadline =
            ::morph::async::detail::saturatingDeadline(std::chrono::steady_clock::now(), _options.spinBeforeSleep);
        for (;;) {
            for (int i = 0; i < 16; ++i) {
                if (!_queue.empty() || _stop.load(std::memory_order_acquire)) {
                    return;
                }
                detail::cpuRelax();
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return;
            }
        }
    }

    // Takes back one registration as idle. False when wakers have claimed every
    // one of them, the caller's included: a permit is then on its way to the
    // caller, which must take it.
    bool withdrawIdle() noexcept {
        auto counts = _counts.load(std::memory_order_relaxed);
        while (idleIn(counts) > 0) {
            if (_counts.compare_exchange_weak(counts, counts - kIdle, std::memory_order_seq_cst)) {
                return true;
            }
        }
        return false;
    }

    // Registers the caller as idle and sleeps until a waker claims it or the
    // pool stops; returns at once when a task is queued after all.
    void sleep() {
        _counts.fetch_add(kIdle, std::memory_order_seq_cst);
        // After the registration: a post whose check did not see it has queued
        // its task before this read.
        if (!_queue.empty() && withdrawIdle()) {
            return;
        }
        std::unique_lock lock{_m};
        while (_permits == 0) {
            if (_stop.load(std::memory_order_seq_cst) && withdrawIdle()) {
                return;
            }
            _cv.wait(lock);
        }
        --_permits;
        lock.unlock();
        _counts.fetch_sub(kWoken, std::memory_order_seq_cst);
    }

    // Blocks until a task can be taken or the pool is stopping and drained.
    // Returns false when the worker should exit.
    bool takeTask(std::function<void()>& task) {
        bool leftWait = false;
        bool maySpin = true;
        for (;;) {
            // Read before the pop, so that the pop of a worker that sees the
            // stop also sees every task queued before it.
            bool const stopping = _stop.load(std::memory_order_seq_cst);
            if (_queue.tryPop(task)) {
                // The tasks behind this one may have counted on the same worker.
                if (leftWait && claimIdleWorker()) {
                    wake();
                }
                return true;
            }
            if (stopping) {
                return false;
            }
            if (maySpin && beginSpin()) {
                spin();
                if (_options.afterSpin) {
                    _options.afterSpin();
                }
                _counts.fetch_sub(kSpinning, std::memory_order_seq_cst);
            } else {
                sleep();
            }
            // One spin per task: a worker that finds nothing after its spin, or
            // after a wake, sleeps.
            maySpin = false;
            leftWait = true;
        }
    }

    void loop() {
        MORPH_THREAD_NAME("morph.pool");
        for (;;) {
            std::function<void()> task;
            if (!takeTask(task)) {
                return;
            }
            try {
                // Stated per task, not once per worker: the scope ends with the
                // task, on a throw too, so a thread never carries this pool's
                // identity into anything it runs afterwards.
                ::core::async::ExecutorScope const scope{coreExecutor()};
                task();
            } catch (const std::exception& exc) {
                // A task failure must not kill the worker or unrelated tasks, but
                // it must not vanish either — log and carry on.
                ::morph::log::logError("[thread-pool] task threw: " + std::string{exc.what()});
            } catch (...) {
                ::morph::log::logError("[thread-pool] task threw unknown exception");
            }
        }
    }

    PoolOptions _options;
    // `_options.maxSpinners`, lowered for the processors the pool may run on; 0 when it never spins.
    std::size_t _maxSpinners;
    std::atomic<bool> _stop{false};
    detail::TaskQueue _queue;
    std::atomic<std::uint64_t> _counts{0};
    // Posters inside wake(); the destructor waits for them.
    std::atomic<std::size_t> _waking{0};
    // Used only to sleep and to wake. `_permits` is how many workers may leave
    // sleep(): one for each worker a waker has claimed.
    std::mutex _m;
    std::condition_variable _cv;
    std::size_t _permits = 0;
    // Last: the workers use everything above.
    std::vector<std::thread> _workers;
};

/// @brief Single-thread executor intended for use on the calling (main) thread.
///
/// Tasks posted from other threads are collected and dispatched only when
/// the caller invokes `runFor()`. Useful in tests or event loops that have no
/// native dispatcher.
class MainThreadExecutor : public IExecutor {
public:
    /// @brief Enqueues @p task to be run on the next `runFor()` call.
    ///
    /// Thread-safe. The task is *not* executed immediately.
    /// @param task Callable to execute.
    void post(std::function<void()> task) override {
        std::scoped_lock const lock{_m};
        _q.push(std::move(task));
        // Notified with the lock held: a consumer that polls (`runOnce()`) can
        // take the task the moment the lock is released and destroy this
        // executor, and a notify after that would touch a destroyed condition
        // variable.
        _cv.notify_all();
    }

    /// @brief Pumps the task queue for up to @p timeout.
    ///
    /// Runs queued tasks one by one. It does **not** return early when the queue
    /// drains: while time remains before the deadline it blocks waiting for
    /// newly posted tasks, and only returns once the deadline is reached (with
    /// any still-queued tasks left for a subsequent call — this is a pump, not a
    /// flush). Exceptions thrown by tasks are logged and execution continues with
    /// the next task.
    ///
    /// Must be called from the thread that "owns" this executor.
    /// @param timeout Maximum wall-clock time to spend draining. A timeout past the clock's range waits for
    ///                tasks without end, as a timeout that long means.
    void runFor(std::chrono::milliseconds timeout) {
        auto const deadline = ::morph::async::detail::saturatingDeadline(std::chrono::steady_clock::now(), timeout);
        while (std::chrono::steady_clock::now() < deadline) {
            std::function<void()> task;
            {
                std::unique_lock lock{_m};
                if (!_cv.wait_until(lock, deadline, [this] { return !_q.empty(); })) {
                    return;
                }
                task = std::move(_q.front());
                _q.pop();
            }
            runTask(std::move(task));
        }
    }

    /// @brief Dequeues and runs at most one pending task, without blocking.
    ///
    /// Never waits for a task to appear: if the queue is empty, returns `false`
    /// immediately. Otherwise pops exactly one task, runs it, and returns `true`
    /// whether or not that task threw. Unlike `runFor()`, there is no wall-clock
    /// wait — this is the single-step primitive for callers (e.g. tests or
    /// external event loops) that want deterministic, one-task-at-a-time control
    /// instead of a timed pump.
    ///
    /// Must be called from the thread that "owns" this executor.
    /// @return `true` if a task was dequeued and run, `false` if the queue was empty.
    bool runOnce() {
        std::function<void()> task;
        {
            std::scoped_lock const lock{_m};
            if (_q.empty()) {
                return false;
            }
            task = std::move(_q.front());
            _q.pop();
        }
        runTask(std::move(task));
        return true;
    }

    /// @brief Runs tasks until the queue is empty, with no wall-clock timeout.
    ///
    /// Repeatedly calls the same dequeue-and-invoke step as `runOnce()` until the
    /// queue reports empty, then returns. It does **not** wait for tasks posted
    /// after draining begins: a task that posts new work while running extends
    /// the drain (the new task is still queued and gets consumed), but `drain()`
    /// never blocks waiting for an *externally* posted task the way `runFor()`
    /// does — it simply stops once the queue is observed empty.
    ///
    /// Must be called from the thread that "owns" this executor.
    void drain() {
        while (runOnce()) {
            // Keep consuming until the queue reports empty.
        }
    }

private:
    void runTask(std::function<void()> task) {
        try {
            // The pumping thread is the caller's own, so the scope must end
            // with the task: the caller runs other code on this thread between
            // pumps.
            ::core::async::ExecutorScope const scope{coreExecutor()};
            task();
        } catch (const std::exception& exc) {
            ::morph::log::logError("[main-thread] callback threw: " + std::string{exc.what()});
        } catch (...) {
            // Mirrors ThreadPoolExecutor::loop's own catch-all. Without it a
            // non-`std::exception` throw unwinds out of runFor()/runOnce()/
            // drain(), each of which documents that a throwing task is logged
            // and the pump continues -- runOnce() promises to return `true`
            // "whether or not that task threw", and would not return at all.
            ::morph::log::logError("[main-thread] callback threw unknown exception");
        }
    }

    std::mutex _m;
    std::condition_variable _cv;
    std::queue<std::function<void()>> _q;
};

namespace detail {

/// @brief Executor that runs each posted task on the posting thread, at once.
///
/// The base of an `OwnerStrand` that should run each task on the thread that
/// posts it (a test's owner with no pool). It is not serial
/// (`isSerial()` is `false`), so it cannot be a `Completion`'s owner: a
/// completion delivered "wherever the producer settled" has no one place its
/// callbacks are attached and run.
///
/// @warning Not a general-purpose executor. Posting to it re-enters the caller,
///          so a handler that takes a lock the posting frame already holds
///          self-deadlocks. Application code that wants "run it now" should
///          call the function instead of posting it.
///
/// States no `ExecutorScope`: the task runs on the caller's thread, so
/// whatever scope is already in force is the right answer to "where am I
/// running". A task posted here from inside a pool task is still on the pool
/// (`runningOn(pool)` stays true); one posted from a thread inside no
/// executor's task is on none.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class InlineExecutor : public IExecutor {
public:
    /// @brief Runs @p task immediately, on the calling thread.
    ///
    /// An empty @p task is ignored rather than invoked, since `std::function`'s
    /// empty state is a legal value to move around and calling it is undefined.
    /// @param task Callable to execute.
    void post(std::function<void()> task) override {
        if (task) {
            task();
        }
    }

    /// @brief Not serial: a task runs on whichever thread posts it, beside
    ///        any other running elsewhere.
    /// @return `false`.
    [[nodiscard]] bool isSerial() const noexcept override { return false; }
};

/// @brief The process-wide `InlineExecutor`.
///
/// A function-local static, so it is constructed on first use and outlives
/// everything built over it.
/// @return Reference to the shared inline executor.
MORPH_API IExecutor& inlineExecutor();

}  // namespace detail

}  // namespace morph::exec
