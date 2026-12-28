// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "../../attributes.hpp"
#include "../model.hpp"
#include "../procedure_types.hpp"
#include "../strand.hpp"
#include "../timeout_scheduler.hpp"
#include "instance_directory.hpp"

/// @file
/// @brief What a backend gives the procedures that run on it: its instance directory, its strands and its timers,
///        behind one interface, and the scope that hands it to a procedure as the procedure starts.
///
/// Specified in `docs/spec/core/procedures.md`, "Local and remote".

namespace morph::jobs::detail {
struct Desk;
}  // namespace morph::jobs::detail

namespace morph::procedure::detail {

/// @brief One shared instance a procedure took a directory reference to.
struct SharedRef {
    /// @brief The instance's id: the key of its strand.
    ::morph::exec::detail::ModelId mid{};
    /// @brief The instance.
    std::shared_ptr<::morph::model::detail::IModelHolder> holder;
    /// @brief The instance's first-action state when the procedure created it; null when it attached to a live one.
    std::shared_ptr<::morph::backend::detail::HydrationState> created;
};

/// @brief A backend's side of its procedures.
///
/// Every member may be called from any thread. A backend that is gone answers `attachShared` with
/// `core::async::OperationCancelled` and ignores `releaseShared`.
// NOLINTBEGIN(cppcoreguidelines-special-member-functions)
class IProcedureHost {
public:
    virtual ~IProcedureHost() = default;

    /// @brief What makes a new instance of a model, for a backend that makes it itself.
    using Factory = std::function<std::unique_ptr<::morph::model::detail::IModelHolder>()>;

    /// @brief What `attachShared` hands back: the reference, or why there is none.
    using Attached = std::function<void(SharedRef, std::exception_ptr)>;

    /// @brief Takes one directory reference to the shared instance for `(typeId, primary)`, creating it if no
    ///        instance holds the key.
    /// @param typeId  The model's type id.
    /// @param primary The key, as `keyToString` writes it.
    /// @param factory Makes the instance on a backend that builds models from their type (`LocalBackend`); a
    ///                server builds it from its registry instead.
    /// @param done    Called once, on any thread, with the reference or the failure.
    virtual void attachShared(std::string typeId, std::string primary, Factory factory, Attached done) = 0;

    /// @brief Gives back one reference `attachShared` handed out.
    /// @param mid The instance.
    virtual void releaseShared(::morph::exec::detail::ModelId mid) = 0;

    /// @brief The strands the backend's instances run on.
    /// @return The strands, shared.
    [[nodiscard]] virtual std::shared_ptr<::morph::exec::detail::ModelStrands> strands() const = 0;

    /// @brief The timers a procedure's waits are bounded by; made on first use.
    /// @return The scheduler, shared, so it outlives every wait that uses it.
    [[nodiscard]] virtual std::shared_ptr<::morph::async::detail::TimeoutScheduler> timeouts() = 0;

    /// @brief How long `acquire` waits for one gate.
    /// @return The backend's acquire timeout.
    [[nodiscard]] virtual std::chrono::milliseconds acquireTimeout() const = 0;

    /// @brief The backend's jobs, for the actions of `morph.Jobs`.
    /// @return The jobs, or null for a backend that runs none.
    [[nodiscard]] virtual std::shared_ptr<::morph::jobs::detail::Desk const> jobs() const { return nullptr; }
};
// NOLINTEND(cppcoreguidelines-special-member-functions)

namespace scope {
/// The host the calling thread's Task handler is starting under; null outside such a start. One object per process:
/// a backend in one shared object names the host that a procedure compiled into another reads.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): per thread, set only by `HostScope`.
MORPH_PROCESS_UNIQUE inline thread_local std::shared_ptr<IProcedureHost> const* current = nullptr;
}  // namespace scope

/// @brief Names @p host as the host of the Task handler a backend starts in this scope.
///
/// A backend installs it around the call that starts a Task handler, so a procedure, which starts synchronously in
/// that call, finds the backend it runs on.
class HostScope {
public:
    /// @param host The backend's host; borrowed for the scope's lifetime.
    explicit HostScope(std::shared_ptr<IProcedureHost> const& host) noexcept
        : _previous{std::exchange(scope::current, &host)} {}
    HostScope(const HostScope&) = delete;
    HostScope& operator=(const HostScope&) = delete;
    HostScope(HostScope&&) = delete;
    HostScope& operator=(HostScope&&) = delete;
    /// @brief Names the host the scope replaced again.
    ~HostScope() { scope::current = _previous; }

private:
    std::shared_ptr<IProcedureHost> const* _previous;
};

/// @brief The host the calling thread's Task handler is starting under.
/// @return The host, or null outside a backend's Task handler start.
[[nodiscard]] inline std::shared_ptr<IProcedureHost> currentHost() {
    return scope::current != nullptr ? *scope::current : nullptr;
}

/// @brief A host's timers, made on first use under the host's own lock.
class LazyTimeouts {
public:
    /// @return The scheduler, made now if this is the first call; a stopped one once `stop()` has run.
    [[nodiscard]] std::shared_ptr<::morph::async::detail::TimeoutScheduler> get() {
        std::scoped_lock const lock{_mtx};
        if (!_scheduler) {
            _scheduler = std::make_shared<::morph::async::detail::TimeoutScheduler>();
            if (_stopped) {
                _scheduler->stop();
            }
        }
        return _scheduler;
    }

    /// @brief Ends the timers: drops every pending one, waits for a callback still running, and arms none
    ///        afterwards. Idempotent; from any thread.
    void stop() {
        std::shared_ptr<::morph::async::detail::TimeoutScheduler> held;
        {
            std::scoped_lock const lock{_mtx};
            _stopped = true;
            held = _scheduler;
        }
        // Outside the lock, so a procedure asking for the scheduler never waits for a running callback.
        if (held) {
            held->stop();
        }
    }

private:
    std::mutex _mtx;
    bool _stopped = false;
    std::shared_ptr<::morph::async::detail::TimeoutScheduler> _scheduler;
};

}  // namespace morph::procedure::detail
