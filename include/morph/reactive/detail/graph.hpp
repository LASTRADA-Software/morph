// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "../../attributes.hpp"
#include "../../core/detail/owner_affinity.hpp"
#include "../../core/detail/owner_probe.hpp"
#include "../../core/executor.hpp"

/// @file
/// @brief The reactive graph's internals: node colours and links, the tracking
///        frame, batching and the flush queue.
///
/// Specified in `docs/spec/reactive/signals.md`.

namespace morph::reactive::detail {

/// @brief The site names a misuse is reported under through `exec::detail::noteOwner`.
namespace site {
/// @brief An operation ran off the Runtime's owner; it is dropped.
inline constexpr char const* kOffOwner = "morph::reactive: off the Runtime's owner";
/// @brief An exception escaped an Effect; the flush stops.
inline constexpr char const* kEffectThrew = "morph::reactive: an exception escaped an Effect";
/// @brief An Effect re-ran more than `maxEffectRunsPerFlush` times in one flush; the flush stops.
inline constexpr char const* kWriteCycle = "morph::reactive: an Effect re-ran past maxEffectRunsPerFlush";
/// @brief A signal was written while a Computed was computing; the write is dropped.
inline constexpr char const* kSetInComputed = "morph::reactive: set() inside a Computed";
/// @brief A Computed read itself; the read throws `std::logic_error`.
inline constexpr char const* kComputedReadsItself = "morph::reactive: a Computed read itself";
/// @brief `Store::send` was called from inside an update; the message is dropped.
inline constexpr char const* kSendInUpdate = "morph::reactive: send() inside an update";
/// @brief `Query::refetch` or `Mutation::run` was called while a Computed was computing; nothing is issued.
inline constexpr char const* kIssueInComputed =
    "morph::reactive: Query::refetch() or Mutation::run() inside a Computed";
/// @brief An exception escaped `RuntimeOptions::afterFlush`; it is dropped.
inline constexpr char const* kAfterFlushThrew = "morph::reactive: an exception escaped afterFlush";
/// @brief A Runtime was destroyed while nodes made from it were alive.
inline constexpr char const* kRuntimeOutlived = "morph::reactive: Runtime destroyed while nodes are alive";
/// @brief A control node was built over a handler whose callbacks are not delivered on the Runtime's owner.
inline constexpr char const* kHandlerExecutor = "morph::reactive: a handler delivers off the Runtime's owner";
}  // namespace site

/// @brief How many times one Effect may run in a single flush unless `RuntimeOptions` says otherwise.
inline constexpr std::size_t kDefaultMaxEffectRunsPerFlush = 100;

/// @brief How many flushes in a row are re-posted after an Effect threw, unless `RuntimeOptions` says otherwise.
inline constexpr std::size_t kDefaultMaxThrowReposts = 3;

/// @brief How many of the latest misuses a runtime keeps the site of.
inline constexpr std::size_t kRecentMisuses = 16;

/// @brief Whether `==` is usable for @p T: declared, and its element types usable too.
///
/// `std::equality_comparable` alone is not enough. The standard containers declare an unconstrained
/// `operator==`, so it holds for a container whose element has no `==`, and comparing two of them then fails
/// to compile. So a range is checked through its element type, and `std::optional`, `std::pair`, `std::tuple`
/// and `std::variant` through theirs.
/// @tparam T The value type, without cv-qualifiers.
template <typename T>
struct EqualityUsable : std::bool_constant<std::equality_comparable<T>> {};

/// @brief A range is usable when it declares `==` and its element type is usable. A range whose element is
///        itself (`std::filesystem::path`) is checked as a plain type.
/// @tparam T The range type.
template <typename T>
    requires std::ranges::range<T const> && (!std::same_as<std::remove_cv_t<std::ranges::range_value_t<T const>>, T>)
struct EqualityUsable<T>
    : std::bool_constant<std::equality_comparable<T> &&
                         EqualityUsable<std::remove_cv_t<std::ranges::range_value_t<T const>>>::value> {};

/// @brief An optional is usable when its value type is.
/// @tparam T The value type.
template <typename T>
struct EqualityUsable<std::optional<T>> : EqualityUsable<std::remove_cv_t<T>> {};

/// @brief A pair is usable when both its types are.
/// @tparam First The first type.
/// @tparam Second The second type.
template <typename First, typename Second>
struct EqualityUsable<std::pair<First, Second>> : std::bool_constant<EqualityUsable<std::remove_cv_t<First>>::value &&
                                                                     EqualityUsable<std::remove_cv_t<Second>>::value> {
};

/// @brief A tuple is usable when every element type is.
/// @tparam Ts The element types.
template <typename... Ts>
struct EqualityUsable<std::tuple<Ts...>> : std::bool_constant<(EqualityUsable<std::remove_cv_t<Ts>>::value && ...)> {};

/// @brief A variant is usable when every alternative is.
/// @tparam Ts The alternatives.
template <typename... Ts>
struct EqualityUsable<std::variant<Ts...>> : std::bool_constant<(EqualityUsable<std::remove_cv_t<Ts>>::value && ...)> {
};

/// @brief The bounds a flush keeps, as `RuntimeOptions` sets them.
struct FlushBounds {
    /// @brief How many times one Effect may run in a single flush before the flush is a write cycle.
    std::size_t maxEffectRunsPerFlush = kDefaultMaxEffectRunsPerFlush;
    /// @brief How many flushes in a row are re-posted after an Effect threw.
    std::size_t maxThrowReposts = kDefaultMaxThrowReposts;
};

/// @brief A node's freshness. Ordered: a later enumerator is staler.
enum class Colour : std::uint8_t {
    Clean,  ///< Up to date.
    Check,  ///< A transitive source changed: pull the sources before deciding to recompute.
    Dirty,  ///< A direct source changed: recompute.
};

class Node;
class TrackingFrame;

/// @brief One entry of the runtime's read stack: a source the run that owns the entry read.
struct TrackedRead {
    /// @brief The source, or null once it was destroyed during the run.
    Node* source = nullptr;
    /// @brief The read mark the source had before this entry: the enclosing run's entry for it, or zero.
    std::size_t outer = 0;
};

/// @brief State shared by one `Runtime` and every node made from it.
///
/// Nodes hold it by `shared_ptr`, so a node that outlives its `Runtime` (a
/// reported misuse) still has a valid core. The posted flush holds it weakly
/// and checks `detach()`, so a flush after the `Runtime` is gone does nothing.
class RuntimeCore : public std::enable_shared_from_this<RuntimeCore> {
public:
    /// @param owner The executor every operation must run on, and the one flushes are posted to. It must
    ///        queue what is posted and run it later, in order: an executor that runs a post inline would
    ///        run Effects inside `set()`. Borrowed: it must outlive the core.
    explicit RuntimeCore(exec::IExecutor& owner MORPH_LIFETIMEBOUND) noexcept : _affinity{owner} {}

    ~RuntimeCore() = default;
    RuntimeCore(RuntimeCore const&) = delete;
    RuntimeCore& operator=(RuntimeCore const&) = delete;
    RuntimeCore(RuntimeCore&&) = delete;
    RuntimeCore& operator=(RuntimeCore&&) = delete;

    /// @brief Whether the calling thread is on the owner, without reporting anything.
    /// @return What `checkOwner()` returns, minus the report.
    [[nodiscard]] bool onOwner() const noexcept { return _affinity.here(); }

    /// @brief Whether the calling thread is on the owner, reporting `site::kOffOwner` when it is not.
    /// @return True on the owner: inside one of its tasks, or anywhere on the thread that built the Runtime
    ///         when that thread was running no executor's task at the time (a Qt slot, `main()`, a test
    ///         body). That second half is a per-thread check: on that thread a task of another executor
    ///         passes too, so running a different executor's tasks there is not detected.
    [[nodiscard]] bool checkOwner() const noexcept {
        if (_affinity.here()) {
            return true;
        }
        report(site::kOffOwner);
        return false;
    }

    /// @brief Reports a misuse: asserts in a debug build, or hands it to an installed owner probe.
    /// @param where One of the `site::` constants.
    void report(char const* where) const noexcept {
        // Counted with atomics: a misuse off the owner is reported from the thread that made it.
        std::uint64_t const index = _misuses.fetch_add(1, std::memory_order_relaxed);
        _recentMisuses.at(index % kRecentMisuses).store(where, std::memory_order_relaxed);
        exec::detail::noteOwner(where, _affinity.owner().coreExecutor(), false);
    }

    /// @brief How many misuses have been reported.
    /// @return The count.
    [[nodiscard]] std::uint64_t misuses() const noexcept { return _misuses.load(std::memory_order_relaxed); }

    /// @brief The sites of the latest misuses, oldest first, at most `kRecentMisuses`.
    /// @return The `site::` constants.
    [[nodiscard]] std::vector<char const*> recentMisuses() const {
        std::uint64_t const total = misuses();
        std::uint64_t const kept = std::min<std::uint64_t>(total, kRecentMisuses);
        std::vector<char const*> sites;
        sites.reserve(static_cast<std::size_t>(kept));
        for (std::uint64_t index = total - kept; index < total; ++index) {
            if (char const* const where = _recentMisuses.at(index % kRecentMisuses).load(std::memory_order_relaxed)) {
                sites.push_back(where);
            }
        }
        return sites;
    }

    /// @brief The owner executor.
    /// @return The executor passed at construction.
    [[nodiscard]] exec::IExecutor& owner() const noexcept { return _affinity.owner(); }

    /// @brief Sets the flush bounds and the after-flush hook.
    /// @param bounds How often one Effect may run in a flush, and how many flushes in a row are re-posted after
    ///        an Effect threw.
    /// @param afterFlush Called after every flush that processed a queued Effect; may be empty.
    void configure(FlushBounds bounds, std::function<void()> afterFlush) {
        _bounds = bounds;
        _afterFlush = std::move(afterFlush);
    }

    /// @brief Opens a batch; batches nest. Opening the outermost one numbers it.
    void beginBatch() noexcept {
        if (_batchDepth++ == 0) {
            ++_batches;
        }
    }

    /// @brief The number of the batch open now: how many outermost batches had been opened when it was.
    /// @return It, or 0 outside every batch.
    [[nodiscard]] std::uint64_t currentBatch() const noexcept { return _batchDepth == 0 ? 0 : _batches; }

    /// @brief How many outermost batches have been opened.
    /// @return The count.
    [[nodiscard]] std::uint64_t batches() const noexcept { return _batches; }

    /// @brief How many flushes ran at least one queued Effect.
    /// @return The count.
    [[nodiscard]] std::uint64_t flushes() const noexcept { return _flushes; }

    /// @brief How many queued Effects the flushes processed, in all.
    /// @return The count.
    [[nodiscard]] std::uint64_t effectsRun() const noexcept { return _effectsRun; }

    /// @brief How many queued Effects the latest flush processed.
    /// @return The count.
    [[nodiscard]] std::uint64_t lastFlushEffects() const noexcept { return _lastFlushEffects; }

    /// @brief The most queued Effects one flush has processed.
    /// @return The count.
    [[nodiscard]] std::uint64_t maxFlushEffects() const noexcept { return _maxFlushEffects; }

    /// @brief Closes a batch; closing the outermost one requests a flush when effects are queued.
    ///
    /// An outermost batch that wrote a source and closed outside a flush is a write from outside the graph, which
    /// starts a new count of the re-posts after a throwing Effect. A batch that only read -- a `Computed` read opens
    /// one -- starts nothing: past the bound it does not post the queue either, which waits for that write.
    void endBatch() {
        if (--_batchDepth == 0) {
            bool const wrote = std::exchange(_wroteInBatch, false);
            if (!_flushing && wrote) {
                _throwReposts = 0;
                _stalled = false;
            }
            if (!_stalled) {
                requestFlush();
            }
        }
    }

    /// @brief Notes that a source was written in the batch open now.
    void noteSourceWrite() noexcept { _wroteInBatch = true; }

    /// @brief Queues an Effect that turned stale. Defined below `Node`.
    /// @param effect The Effect node.
    void enqueue(Node& effect);

    /// @brief Posts one flush to the owner, unless one is already requested or running, nothing is
    ///        queued, or the Runtime is gone.
    void requestFlush() {
        if (_flushing || _isFlushRequested || _queue.empty() || _detached) {
            return;
        }
        // Set before posting, so the flag is already down again if the flush runs inside post().
        _isFlushRequested = true;
        try {
            _affinity.owner().post([weak = weak_from_this()] {
                if (auto const core = weak.lock()) {
                    core->flush();
                }
            });
        } catch (...) {
            // Nothing was posted: the queue is kept, and the next write posts again.
            _isFlushRequested = false;
            throw;
        }
    }

    /// @brief Runs every queued Effect that a source change really affects. Defined below `Node`.
    void flush();

    /// @brief Removes every reference the core holds to a node being destroyed. Defined below `Node`.
    /// @param node The node.
    void forget(Node& node) noexcept;

    /// @brief The innermost tracking frame, or null outside every tracked run.
    /// @return The frame reads register with.
    [[nodiscard]] TrackingFrame* tracking() const noexcept { return _tracking; }

    /// @brief Installs the innermost tracking frame.
    /// @param frame The frame, or null.
    void setTracking(TrackingFrame* frame) noexcept { _tracking = frame; }

    /// @brief The reads of every open tracked run, the innermost run's on top.
    ///
    /// One stack for all runs, so a run allocates nothing for its reads once the stack has grown to the largest
    /// number of reads open at once.
    /// @return The stack.
    [[nodiscard]] std::vector<TrackedRead>& reads() noexcept { return _reads; }

    /// @brief Whether a Computed is computing on this runtime.
    /// @return True between `enterComputed()` and the matching `leaveComputed()`.
    [[nodiscard]] bool isComputing() const noexcept { return _computing != 0; }

    /// @brief Marks a Computed as computing.
    void enterComputed() noexcept { ++_computing; }

    /// @brief Marks a Computed as done computing.
    void leaveComputed() noexcept { --_computing; }

    /// @brief Marks the start of a widget callback.
    void enterWidgetEvent() noexcept { ++_widgetEventDepth; }

    /// @brief Marks the end of a widget callback.
    void leaveWidgetEvent() noexcept { --_widgetEventDepth; }

    /// @brief How deeply batches are nested on the owner.
    /// @return Zero outside every batch.
    [[nodiscard]] std::size_t batchDepth() const noexcept { return _batchDepth; }

    /// @brief Whether a widget callback is running on the owner.
    /// @return True between `enterWidgetEvent()` and the matching `leaveWidgetEvent()`.
    [[nodiscard]] bool isInWidgetEvent() const noexcept { return _widgetEventDepth != 0; }

    /// @brief Whether a flush is posted and has not run yet.
    /// @return The coalescing flag.
    [[nodiscard]] bool isFlushRequested() const noexcept { return _isFlushRequested; }

    /// @brief Marks the Runtime as gone: flushes do nothing from now on.
    void detach() noexcept { _detached = true; }

    /// @brief Counts a node made from this runtime.
    /// @return The node's creation order: greater than that of every node made from this runtime before it.
    [[nodiscard]] std::uint64_t nodeCreated() noexcept {
        ++_liveNodes;
        return ++_createdNodes;
    }

    /// @brief Counts a node destroyed.
    void nodeDestroyed() noexcept { --_liveNodes; }

    /// @brief How many nodes made from this runtime are alive.
    /// @return The live-node count.
    [[nodiscard]] std::size_t liveNodes() const noexcept { return _liveNodes; }

private:
    void dropQueue() noexcept;
    void unqueue(Node& effect) noexcept;
    void siftUp(std::size_t slot) noexcept;

    exec::detail::OwnerAffinity _affinity;
    // A binary heap ordered by depth, then creation, the shallowest and oldest on top: see `flush()`. Each queued
    // node knows its place in it, so one that is destroyed leaves the queue without a search.
    std::vector<Node*> _queue;
    std::vector<TrackedRead> _reads;
    std::function<void()> _afterFlush;
    TrackingFrame* _tracking = nullptr;
    FlushBounds _bounds;
    // Flushes re-posted in a row after an Effect threw.
    std::size_t _throwReposts = 0;
    // Whether a source was written since the outermost batch opened; see endBatch.
    bool _wroteInBatch = false;
    // Whether the queue is waiting for a write: the last flush stopped on a throw past the re-post bound.
    bool _stalled = false;
    std::size_t _batchDepth = 0;
    std::size_t _computing = 0;
    std::size_t _widgetEventDepth = 0;
    std::size_t _liveNodes = 0;
    std::uint64_t _createdNodes = 0;
    std::uint64_t _flushEpoch = 0;
    std::uint64_t _batches = 0;
    std::uint64_t _flushes = 0;
    std::uint64_t _effectsRun = 0;
    std::uint64_t _lastFlushEffects = 0;
    std::uint64_t _maxFlushEffects = 0;
    mutable std::atomic<std::uint64_t> _misuses{0};
    mutable std::array<std::atomic<char const*>, kRecentMisuses> _recentMisuses{};
    bool _isFlushRequested = false;
    bool _flushing = false;
    bool _detached = false;
};

/// @brief Collects the sources one tracked run reads, and restores the previous frame when it ends.
///
/// A frame whose observer is null is an untracked region: reads inside it subscribe nothing.
///
/// Frames nest strictly, so the frames of one runtime share the core's read stack: a frame's reads are the entries
/// from where it opened to the top. A source's read mark is one more than its topmost entry's index, which answers
/// "has this run read it" without a search. An entry keeps the mark it replaced, so closing a nested run that read
/// the same source gives the enclosing run its own mark back.
class TrackingFrame {
public:
    /// @param core The runtime core.
    /// @param observer The node whose run this is, or null for an untracked region.
    TrackingFrame(RuntimeCore& core, Node* observer) noexcept
        : _core{&core}, _previous{core.tracking()}, _observer{observer}, _base{core.reads().size()} {
        core.setTracking(this);
    }

    /// @brief Reinstalls the enclosing frame and takes this run's reads off the stack. Defined below `Node`.
    ~TrackingFrame();
    TrackingFrame(TrackingFrame const&) = delete;
    TrackingFrame& operator=(TrackingFrame const&) = delete;
    TrackingFrame(TrackingFrame&&) = delete;
    TrackingFrame& operator=(TrackingFrame&&) = delete;

    /// @brief Records that the run read @p source; a no-op in an untracked region. Defined below `Node`.
    /// @param source The node read.
    void add(Node& source);

    /// @brief When @p node, which is being destroyed, is this frame's observer, the frame stops recording and
    ///        remembers that its observer is gone.
    /// @param node The node.
    void forgetObserver(Node const& node) noexcept {
        if (&node == _observer) {
            _observer = nullptr;
            _observerDestroyed = true;
        }
    }

    /// @brief Whether the observer was destroyed during the run: a body may destroy its own node (a
    ///        remount inside an Effect), and the node's run must not touch it afterwards.
    /// @return True once the observer's destructor has run.
    [[nodiscard]] bool observerDestroyed() const noexcept { return _observerDestroyed; }

    /// @brief The sources this run read, deduplicated, in first-read order; one destroyed since is null. Only the
    ///        innermost frame's are the top of the stack, so only its run may ask.
    /// @return The entries, valid until the next read or frame.
    [[nodiscard]] std::span<TrackedRead const> reads() const noexcept {
        return std::span<TrackedRead const>{_core->reads()}.subspan(_base);
    }

    /// @brief Where this run's reads start on the stack.
    /// @return The index of its first entry.
    [[nodiscard]] std::size_t base() const noexcept { return _base; }

    /// @brief The enclosing frame.
    /// @return The frame that was innermost when this one was opened, or null.
    [[nodiscard]] TrackingFrame* previous() const noexcept { return _previous; }

private:
    RuntimeCore* _core;
    TrackingFrame* _previous;
    Node* _observer;
    std::size_t _base;
    bool _observerDestroyed = false;
};

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access) -- every index here is a slot or mark the graph maintains for the container it indexes, read in destructors and noexcept walks where at() could only terminate

/// @brief A graph node: a source (Signal), an observer (Effect), or both (Computed).
///
/// Non-copyable and non-movable: other nodes hold raw pointers to it, and its
/// destructor unlinks it in both directions. Each end of a link knows its slot at the
/// other end, so unlinking costs the same however many links either node has: an
/// observer's slot is filled with the last one (the order of observers means nothing),
/// and a source's is left null (the order of sources is the pull's). A derived node supplies `recompute()`
/// and `isEffect()` as private overrides; only `Node` calls them.
///
/// A node may be destroyed while it is being brought up to date (an Effect body
/// that remounts the view owning it). The destructor tells the running pull and
/// the running tracking frame, and neither touches the node again.
class Node {
public:
    /// @brief Constructs a node. Off the owner this is reported (`site::kOffOwner`) and the node is
    ///        not counted towards the core's live nodes, whose counter belongs to the owner.
    /// @param core The runtime core this node belongs to.
    /// @param depth How deeply the scope owning this node is nested; queued Effects run shallowest first.
    explicit Node(std::shared_ptr<RuntimeCore> core, std::size_t depth = 0)
        : _core{std::move(core)}, _depth{depth}, _bornOnOwner{_core->checkOwner()} {
        if (_bornOnOwner) {
            _creationOrder = _core->nodeCreated();
        }
    }

    /// @brief Unlinks this node from its sources and observers, drops every reference the core holds
    ///        to it, and tells a pull running on it that it is gone.
    ///
    /// Destroying a node off the owner is a misuse. It is reported (`site::kOffOwner`) but cannot be
    /// refused: the destructor still edits the owner's graph, queue and counters, and what that does
    /// beyond the report is undefined.
    virtual ~Node() {
        static_cast<void>(_core->checkOwner());
        if (_destroyedWatch != nullptr) {
            *_destroyedWatch = true;
        }
        for (SourceLink const& link : _sources) {
            if (link.source != nullptr) {
                link.source->dropObserver(link.slot);
            }
        }
        for (ObserverLink const& link : _observers) {
            link.observer->_sources[link.slot].source = nullptr;
        }
        _core->forget(*this);
        if (_bornOnOwner) {
            _core->nodeDestroyed();
        }
    }

    Node(Node const&) = delete;
    Node& operator=(Node const&) = delete;
    Node(Node&&) = delete;
    Node& operator=(Node&&) = delete;

    /// @brief Push phase: raises this node to @p colour and marks its observers Check.
    ///
    /// An Effect is queued when it leaves Clean. A node already at least as stale stops the walk, because
    /// its observers were marked when it turned stale, unless an observer has since ended Clean above it
    /// (`exposeStaleSources()`); then the walk passes through it once.
    /// @param colour Dirty for a direct observer of a change, Check for a transitive one.
    // NOLINTNEXTLINE(misc-no-recursion) -- the recursion depth is the graph's depth
    void markStale(Colour colour) {
        if (_colour >= colour && !_staleAboveClean) {
            return;
        }
        if (_colour < colour) {
            if (_colour == Colour::Clean && isEffect()) {
                // Queued before the colour changes: an enqueue that fails to allocate leaves the node
                // Clean, so a later walk that reaches it queues it again.
                _core->enqueue(*this);
            }
            _colour = colour;
        }
        // Cleared before the walk: two flagged nodes can observe each other (a cycle a refused self-read
        // leaves linked), and a revisit must stop here. Restored if the walk throws, so the next write
        // passes through again; a node this walk raised from Clean is not flagged, and an Effect behind
        // it whose enqueue failed is not reached again.
        bool const flagged = std::exchange(_staleAboveClean, false);
        try {
            for (ObserverLink const& link : _observers) {
                link.observer->markStale(Colour::Check);
            }
        } catch (...) {
            _staleAboveClean = flagged;
            throw;
        }
    }

    /// @brief Pull phase: brings this node up to date, recomputing only if a source really changed.
    ///
    /// A pull that throws leaves the node Clean (so later changes still reach it) and rethrows. A pull
    /// during which the node is destroyed returns without touching it.
    /// @return False when the node was destroyed during the pull: the caller must not touch it either.
    // GCC sees `_destroyedWatch` keep the address of the local `destroyed` on the path where the
    // node is destroyed during the pull. On that path `this` is gone too and nothing reads the
    // member again; on every other path `endPull` restores the enclosing watch before returning.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
    // NOLINTNEXTLINE(misc-no-recursion) -- the recursion depth is the graph's depth
    bool updateIfNecessary() {
        bool destroyed = false;
        bool* const enclosing = std::exchange(_destroyedWatch, &destroyed);
        // Once the pull has destroyed this node, `this` is gone: not even a member call may follow.
        auto const finish = [&] {
            if (destroyed) {
                if (enclosing != nullptr) {
                    *enclosing = true;
                }
                return;
            }
            endPull(enclosing);
        };
        try {
            pull(destroyed);
        } catch (...) {
            finish();
            throw;
        }
        finish();
        return !destroyed;
    }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

    /// @brief Counts one run of this Effect in the flush numbered @p epoch.
    /// @param epoch The current flush's number.
    /// @return How many times it has run in that flush, this one included.
    [[nodiscard]] std::size_t countRun(std::uint64_t epoch) noexcept {
        if (_epoch != epoch) {
            _epoch = epoch;
            _runs = 0;
        }
        return ++_runs;
    }

    /// @brief How deeply the scope owning this node is nested; the flush runs shallower Effects first.
    /// @return Zero for a node no scope owns.
    [[nodiscard]] std::size_t depth() const noexcept { return _depth; }

    /// @brief Whether this node runs after @p other when both are queued: it is deeper, or as deep and newer.
    /// @param other The other node.
    /// @return The flush queue's ordering.
    [[nodiscard]] bool runsAfter(Node const& other) const noexcept {
        return std::pair{_depth, _creationOrder} > std::pair{other._depth, other._creationOrder};
    }

    /// @brief Where this node stands in its runtime's creation order; among Effects of one depth, the flush
    ///        runs older ones first.
    /// @return Greater than that of every node made from the same runtime before it; zero for a node
    ///         constructed off the owner, which is never queued.
    [[nodiscard]] std::uint64_t creationOrder() const noexcept { return _creationOrder; }

    /// @brief Marks this node Clean without running it (a dropped queue entry).
    void settle() noexcept {
        _colour = Colour::Clean;
        exposeStaleSources();
    }

protected:
    /// @brief The runtime core.
    /// @return The core this node belongs to.
    [[nodiscard]] RuntimeCore& core() const noexcept { return *_core; }

    /// @brief Whether this node was constructed on the owner; one that was not is refused its work.
    /// @return The owner check the constructor made.
    [[nodiscard]] bool bornOnOwner() const noexcept { return _bornOnOwner; }

    /// @brief Registers this node as a source of the innermost tracked run, if any.
    void trackRead() const {
        if (TrackingFrame* const frame = _core->tracking(); frame != nullptr) {
            // Reading is logically const; the dependency link is bookkeeping.
            frame->add(const_cast<Node&>(*this));  // NOLINT(cppcoreguidelines-pro-type-const-cast)
        }
    }

    /// @brief Marks this node Dirty, so the next pull recomputes it.
    void forceDirty() noexcept { _colour = Colour::Dirty; }

    /// @brief Whether a pull is bringing this node up to date right now. A read of the node from inside
    ///        that pull can only come from its own run or from a source's run that reads it: a cycle.
    /// @return True between the start and the end of `updateIfNecessary()` on this node.
    [[nodiscard]] bool isPulling() const noexcept { return _destroyedWatch != nullptr; }

    /// @brief Marks every observer of this node @p colour.
    /// @param colour The colour to raise them to.
    void markObserversStale(Colour colour) {
        for (ObserverLink const& link : _observers) {
            link.observer->markStale(colour);
        }
    }

    /// @brief Replaces this node's sources with those its run read, unlinking the ones no longer read.
    ///
    /// Strong guarantee: building and linking the new sources are the only steps that allocate, and they run
    /// first; if one throws, the links made are undone, so no source keeps a link this node does not list.
    /// @param frame The run's frame, still open and innermost.
    void adoptSources(TrackingFrame const& frame) {
        if (_sources.empty()) {
            adoptFirst(frame);
            return;
        }
        if (std::ranges::equal(frame.reads(), _sources, {}, &TrackedRead::source, &SourceLink::source)) {
            return;
        }
        std::vector<SourceLink> fresh = linksTo(frame);
        linkFresh(fresh, frame);
        for (SourceLink const& old : _sources) {
            if (old.source == nullptr) {
                continue;
            }
            if (wasRead(frame, *old.source)) {
                old.source->_observers[old.slot].slot = placeIn(frame, *old.source);
            } else {
                old.source->dropObserver(old.slot);
            }
        }
        _sources = std::move(fresh);
    }

    /// @brief Adds what the run read to this node's sources without dropping any: what a failed run keeps. The
    ///        run's come first, then the older ones it did not reach.
    /// @param frame The run's frame, still open and innermost.
    void mergeSources(TrackingFrame& frame) {
        for (SourceLink const& link : _sources) {
            if (link.source != nullptr) {
                frame.add(*link.source);
            }
        }
        adoptSources(frame);
    }

private:
    friend class RuntimeCore;
    friend class TrackingFrame;

    // A slot not known yet, while `adoptSources` builds the new links.
    static constexpr std::size_t kNotLinked = static_cast<std::size_t>(-1);

    // `slot` is this link's other end: its index in `source->_observers`. A null source was destroyed.
    struct SourceLink {
        Node* source;
        std::size_t slot;
    };

    // `slot` is this link's other end: its index in `observer->_sources`.
    struct ObserverLink {
        Node* observer;
        std::size_t slot;
    };

    // Whether the run of `frame` read `source`.
    [[nodiscard]] static bool wasRead(TrackingFrame const& frame, Node const& source) noexcept {
        return source._readMark > frame.base();
    }

    // Where `source`, which the run of `frame` read, stands among that run's reads.
    [[nodiscard]] static std::size_t placeIn(TrackingFrame const& frame, Node const& source) noexcept {
        return source._readMark - 1 - frame.base();
    }

    // A link to each source the run read: with its slot when this node is linked to the source already, else
    // `kNotLinked`.
    [[nodiscard]] std::vector<SourceLink> linksTo(TrackingFrame const& frame) const {
        auto const reads = frame.reads();
        std::vector<SourceLink> fresh;
        fresh.reserve(reads.size());
        for (TrackedRead const& read : reads) {
            fresh.push_back({.source = read.source, .slot = kNotLinked});
        }
        for (SourceLink const& old : _sources) {
            if (old.source != nullptr && wasRead(frame, *old.source)) {
                fresh[placeIn(frame, *old.source)].slot = old.slot;
            }
        }
        return fresh;
    }

    // Links a run's reads when this node has no sources yet, as every node's first run does: with nothing to keep
    // or re-slot, each read is linked straight into `_sources`, its source gets back the read mark it had before the
    // run, and the reads leave the stack, so the frame's destructor has none to walk. A read after this, which no run
    // adopts, is pushed and then popped by the destructor. If a link throws, every link made so far is the last of
    // its source's observers, so popping them undoes it, and the reads leave the stack all the same.
    void adoptFirst(TrackingFrame const& frame) {
        std::vector<TrackedRead>& stack = _core->reads();
        std::size_t const base = frame.base();
        if (stack.size() == base) {
            return;
        }
        auto const reads = std::span{stack}.subspan(base);
        try {
            _sources.reserve(reads.size());
            for (TrackedRead const& read : reads) {
                Node* const source = read.source;
                std::size_t slot = kNotLinked;
                if (source != nullptr) {
                    slot = source->_observers.size();
                    source->_observers.push_back({.observer = this, .slot = _sources.size()});
                    source->_readMark = read.outer;
                }
                _sources.push_back({.source = source, .slot = slot});
            }
        } catch (...) {
            for (SourceLink const& link : _sources) {
                if (link.source != nullptr) {
                    link.source->_observers.pop_back();
                }
            }
            _sources.clear();
            for (TrackedRead const& read : reads) {
                if (read.source != nullptr) {
                    read.source->_readMark = read.outer;
                }
            }
            stack.resize(base);
            throw;
        }
        stack.resize(base);
    }

    // Links the sources `fresh` has no slot for; if that throws, undoes the links it made.
    void linkFresh(std::vector<SourceLink>& fresh, TrackingFrame const& frame) {
        std::size_t linked = 0;
        try {
            for (; linked < fresh.size(); ++linked) {
                SourceLink& link = fresh[linked];
                if (link.source != nullptr && link.slot == kNotLinked) {
                    link.source->_observers.push_back({.observer = this, .slot = linked});
                    link.slot = link.source->_observers.size() - 1;
                }
            }
        } catch (...) {
            unlinkFresh(fresh, linked, frame);
            throw;
        }
    }

    // Undoes what `linkFresh` did for the first `count` of `fresh`. What is left after blanking the links kept is
    // what was linked there, each the last of its source's observers.
    void unlinkFresh(std::vector<SourceLink>& fresh, std::size_t count, TrackingFrame const& frame) const noexcept {
        for (SourceLink const& old : _sources) {
            if (old.source != nullptr && wasRead(frame, *old.source)) {
                fresh[placeIn(frame, *old.source)].source = nullptr;
            }
        }
        for (SourceLink const& link : std::span{fresh}.first(count)) {
            if (link.source != nullptr) {
                link.source->_observers.pop_back();
            }
        }
    }

    // Takes the observer at `slot` out by moving the last one there. The observers' order is not observable: a
    // write marks all of them, and the flush queue orders the Effects itself.
    void dropObserver(std::size_t slot) noexcept {
        _observers[slot] = _observers.back();
        _observers.pop_back();
        if (slot < _observers.size()) {
            ObserverLink const& moved = _observers[slot];
            moved.observer->_sources[moved.slot].slot = slot;
        }
    }

    /// @brief Brings the node's value up to date.
    /// @return True when observers must treat the value as changed.
    virtual bool recompute() = 0;

    /// @brief Whether this node is an Effect, which the flush queue runs.
    /// @return False unless overridden.
    [[nodiscard]] virtual bool isEffect() const noexcept { return false; }

    // Returns as soon as `destroyed` is set: from then on `this` is gone.
    // NOLINTNEXTLINE(misc-no-recursion) -- the recursion depth is the graph's depth
    void pull(bool const& destroyed) {
        if (_colour == Colour::Check) {
            // By index: in a cycle that a refused self-read leaves linked, a source's pull can pull this node again,
            // and that pull may replace `_sources` under this loop. A source destroyed by its own pull leaves a null.
            // NOLINTNEXTLINE(modernize-loop-convert) -- a nested pull may reallocate `_sources`
            for (std::size_t i = 0; i < _sources.size(); ++i) {
                Node* const source = _sources[i].source;
                if (source == nullptr) {
                    continue;
                }
                source->updateIfNecessary();
                if (destroyed) {
                    return;
                }
                if (_colour == Colour::Dirty) {
                    break;
                }
            }
        }
        if (_colour == Colour::Dirty) {
            bool const changed = recompute();
            if (destroyed) {
                return;
            }
            if (changed) {
                markObserversStale(Colour::Dirty);
            }
        }
    }

    void endPull(bool* enclosing) noexcept {
        _destroyedWatch = enclosing;
        _colour = Colour::Clean;
        _staleAboveClean = false;
        exposeStaleSources();
    }

    // This node is Clean while a source may still be stale: an Effect settled by a write cycle without
    // running, an Effect whose run wrote a source of a Computed it had read (the write cannot mark the
    // running Effect), or a run that threw before reading every source. A stale source stops the next
    // write's walk, so this node would never hear of it. Each stale source is flagged, so that walk
    // passes through it once, and its own sources are visited the same way; the visit stops at a Clean
    // source, whose walk passes anyway, and at one already flagged, whose sources were visited when it
    // was flagged. Colours are kept, so the next pull still recomputes exactly what changed.
    // NOLINTNEXTLINE(misc-no-recursion) -- the recursion depth is the graph's depth
    void exposeStaleSources() noexcept {
        for (SourceLink const& link : _sources) {
            Node* const source = link.source;
            if (source != nullptr && source->_colour != Colour::Clean && !source->_staleAboveClean) {
                source->_staleAboveClean = true;
                source->exposeStaleSources();
            }
        }
    }

    std::shared_ptr<RuntimeCore> _core;
    // In the order the last run first read them, which is the order a pull brings them up to date in.
    std::vector<SourceLink> _sources;
    std::vector<ObserverLink> _observers;
    // One more than the index of this node's topmost entry on the core's read stack; zero while no open run has
    // read it.
    std::size_t _readMark = 0;
    // One more than this node's index in the flush queue; zero while it is not queued.
    std::size_t _queueMark = 0;
    // Points at the running pull's flag while one runs on this node.
    bool* _destroyedWatch = nullptr;
    std::uint64_t _epoch = 0;
    std::uint64_t _creationOrder = 0;
    std::size_t _depth;
    std::size_t _runs = 0;
    Colour _colour = Colour::Clean;
    // Stale, with an observer that may be Clean: the next markStale walks through instead of stopping.
    bool _staleAboveClean = false;
    bool _bornOnOwner;
};

inline TrackingFrame::~TrackingFrame() {
    auto& stack = _core->reads();
    for (; stack.size() > _base; stack.pop_back()) {
        if (TrackedRead const& top = stack.back(); top.source != nullptr) {
            top.source->_readMark = top.outer;
        }
    }
    _core->setTracking(_previous);
}

inline void TrackingFrame::add(Node& source) {
    if (_observer == nullptr || source._readMark > _base) {
        return;
    }
    auto& stack = _core->reads();
    stack.push_back({.source = &source, .outer = source._readMark});
    source._readMark = stack.size();
}

inline void RuntimeCore::enqueue(Node& effect) {
    _queue.push_back(&effect);
    effect._queueMark = _queue.size();
    siftUp(_queue.size() - 1);
}

inline void RuntimeCore::unqueue(Node& effect) noexcept {
    std::size_t slot = std::exchange(effect._queueMark, 0) - 1;
    Node* const last = _queue.back();
    _queue.pop_back();
    if (last == &effect) {
        return;
    }
    // The gap moves down past the earlier child of each level, then the last node rises from it to its place: the
    // last node nearly always belongs near the bottom, so this compares once a level instead of twice. It may also
    // come from another branch and belong above the slot the gap started at, which rising covers too.
    for (std::size_t child = (2 * slot) + 1; child < _queue.size(); child = (2 * slot) + 1) {
        if (child + 1 < _queue.size() && _queue[child]->runsAfter(*_queue[child + 1])) {
            ++child;
        }
        _queue[slot] = _queue[child];
        _queue[slot]->_queueMark = slot + 1;
        slot = child;
    }
    _queue[slot] = last;
    siftUp(slot);
}

inline void RuntimeCore::siftUp(std::size_t slot) noexcept {
    Node* const node = _queue[slot];
    while (slot != 0) {
        std::size_t const parent = (slot - 1) / 2;
        if (!_queue[parent]->runsAfter(*node)) {
            break;
        }
        _queue[slot] = _queue[parent];
        _queue[slot]->_queueMark = slot + 1;
        slot = parent;
    }
    _queue[slot] = node;
    node->_queueMark = slot + 1;
}

// Queued Effects run shallowest scope first, then oldest first. An owner's Effects therefore run before those
// of the scopes it owns, and an Effect a run creates is newer than the run's own Effect: either way a parent
// runs before every child it mounted, and unmounts a child before that child can see the state the parent
// is leaving, whatever order the writes came in. Each run is pulled, so the order changes nothing a run
// reads: only which Effects still exist to run.
inline void RuntimeCore::flush() {
    _isFlushRequested = false;
    if (_detached || _queue.empty()) {
        return;
    }
    if (_widgetEventDepth != 0) {
        // A nested event loop inside a widget handler (a modal dialog) ran this flush. A remount must not
        // destroy the widget whose handler is on the stack, so the queue waits: the widget event's batch is
        // still open, and closing it, at the end of the outermost widget event, posts the flush again. Not
        // re-posting here keeps the nested loop from spinning on it.
        return;
    }
    _flushing = true;
    ++_flushEpoch;
    ++_flushes;
    _lastFlushEffects = 0;
    bool stopped = false;
    while (!_queue.empty()) {
        Node* const effect = _queue.front();
        unqueue(*effect);
        ++_effectsRun;
        _maxFlushEffects = std::max(_maxFlushEffects, ++_lastFlushEffects);
        if (effect->countRun(_flushEpoch) > _bounds.maxEffectRunsPerFlush) {
            report(site::kWriteCycle);
            effect->settle();
            dropQueue();
            break;
        }
        try {
            effect->updateIfNecessary();
        } catch (...) {
            report(site::kEffectThrew);
            stopped = true;
            break;
        }
    }
    _flushing = false;
    if (!stopped) {
        _throwReposts = 0;
        _stalled = false;
    } else if (_throwReposts < _bounds.maxThrowReposts) {
        // What is still queued runs in a flush of its own, so a defect does not stall it until the next write;
        // a bounded number of times in a row, so an Effect that throws on every run cannot loop for ever. Past
        // the bound the queue waits for the next write.
        ++_throwReposts;
        requestFlush();
    } else {
        _stalled = true;
    }
    if (_afterFlush) {
        // The hook runs as a task of the owner executor, which has no use for the exception; the flush is
        // already complete, so reporting it loses nothing.
        try {
            _afterFlush();
        } catch (...) {
            report(site::kAfterFlushThrew);
        }
    }
}

inline void RuntimeCore::forget(Node& node) noexcept {
    if (node._queueMark != 0) {
        unqueue(node);
    }
    for (std::size_t mark = std::exchange(node._readMark, 0); mark != 0; mark = _reads[mark - 1].outer) {
        _reads[mark - 1].source = nullptr;
    }
    for (TrackingFrame* frame = _tracking; frame != nullptr; frame = frame->previous()) {
        frame->forgetObserver(node);
    }
}

inline void RuntimeCore::dropQueue() noexcept {
    for (Node* const node : _queue) {
        node->_queueMark = 0;
        node->settle();
    }
    _queue.clear();
}

// NOLINTEND(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)

/// @brief Opens a batch for its lifetime.
class BatchScope {
public:
    /// @param core The runtime core.
    explicit BatchScope(RuntimeCore& core) noexcept : _core{&core} { core.beginBatch(); }
    /// @brief Closes the batch; closing the outermost one requests a flush when effects are queued.
    ~BatchScope() {
        try {
            _core->endBatch();
        } catch (...) {  // NOLINT(bugprone-empty-catch)
            // Posting the flush failed to allocate. The queue is kept and the next write posts again.
        }
    }
    BatchScope(BatchScope const&) = delete;
    BatchScope& operator=(BatchScope const&) = delete;
    BatchScope(BatchScope&&) = delete;
    BatchScope& operator=(BatchScope&&) = delete;

private:
    RuntimeCore* _core;
};

/// @brief Marks a widget callback for its lifetime.
class WidgetEventScope {
public:
    /// @param core The runtime core.
    explicit WidgetEventScope(RuntimeCore& core) noexcept : _core{&core} { core.enterWidgetEvent(); }
    /// @brief Marks the end of the widget callback.
    ~WidgetEventScope() { _core->leaveWidgetEvent(); }
    WidgetEventScope(WidgetEventScope const&) = delete;
    WidgetEventScope& operator=(WidgetEventScope const&) = delete;
    WidgetEventScope(WidgetEventScope&&) = delete;
    WidgetEventScope& operator=(WidgetEventScope&&) = delete;

private:
    RuntimeCore* _core;
};

}  // namespace morph::reactive::detail
