// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <core/async/Cancellation.hpp>
#include <core/async/ExecutorContext.hpp>
#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "../journal/action_log.hpp"
#include "../session/session.hpp"
#include "coroutine.hpp"
#include "detail/action_guard_core.hpp"
#include "detail/procedure_host.hpp"
#include "detail/task_handler.hpp"
#include "effects.hpp"
#include "logger.hpp"
#include "model.hpp"
#include "model_facts.hpp"
#include "model_key.hpp"
#include "procedure_types.hpp"
#include "registry.hpp"

/// @file
/// @brief Procedures: one server-side operation over several model instances, called by a client as an action of
///        `morph::procedure::Procedures`, that acquires the live instances it works on from a context and is
///        validated, authorized, journaled and announced once.
///
/// Specified in `docs/spec/core/procedures.md`.

namespace morph::procedure {

/// @brief The key `acquire` takes for a stateless model: it gets an instance of its own, with no key.
struct Temporary {};

/// @brief The one `Temporary` value.
inline constexpr Temporary temporary{};

class ProcedureContext;
template <typename Model>
class Acquired;
struct Procedures;

namespace detail {

/// @brief Whether @p M keeps no state, so `acquire` gives it a temporary instance.
/// @tparam M The model type.
template <typename M>
inline constexpr bool kStateless = ::morph::model::ModelFacts<M>::stateless;

/// @brief The key `acquire` takes for @p M; refuses a model it cannot acquire.
/// @tparam M The model type.
template <typename M>
struct AcquireKeyOf {
    static_assert(!std::same_as<M, M>,
                  "acquire refuses a model that is neither stateless nor keyed: each handler of it has a private "
                  "instance, so there is no one instance for a procedure to change");
    /// @brief Never used: the assertion above stops the build.
    using type = Temporary;
};

/// @brief A stateless model's key: none.
/// @tparam M The model type.
template <typename M>
    requires kStateless<M>
struct AcquireKeyOf<M> {
    /// @brief The key type.
    using type = Temporary;
};

/// @brief A keyed, stateful model's key: its primary key.
/// @tparam M The model type.
template <typename M>
    requires(!kStateless<M> && ::morph::model::KeyedModel<M>)
struct AcquireKeyOf<M> {
    /// @brief The key type.
    using type = ::morph::model::PrimaryKeyOf<M>;
};

}  // namespace detail

/// @brief The key `ProcedureContext::acquire` takes for @p M: `Temporary` for a stateless model, its primary key for
///        a keyed one.
/// @tparam M The model type.
template <typename M>
using AcquireKey = detail::AcquireKeyOf<M>::type;

namespace detail {

/// @brief Concept satisfied by a model that declares `void onProcedureIncomplete(Incomplete const&)`.
template <typename M>
concept IncompleteAware = requires(M& model, Incomplete const& what) {
    { model.onProcedureIncomplete(what) } -> std::same_as<void>;
};

/// @brief An empty value, for a wait that yields nothing.
struct Unit {};

/// @brief One result that another thread delivers and a coroutine awaits: the first `resolve` or `reject` wins, and
///        the awaiting coroutine resumes on the executor it suspended on.
/// @tparam T The value type.
template <typename T>
class Pending {
public:
    /// @brief Delivers @p value, unless the result is already settled. A value that throws while it is stored is
    ///        delivered as that failure, so the awaiting coroutine always resumes.
    /// @param value The value.
    /// @return Whether this call settled it.
    bool resolve(T value) {
        if (_claimed.exchange(true, std::memory_order_acq_rel)) {
            return false;
        }
        try {
            _value.emplace(std::move(value));
        } catch (...) {
            _error = std::current_exception();
        }
        finish();
        return true;
    }

    /// @brief Delivers @p error, unless the result is already settled.
    /// @param error The failure.
    /// @return Whether this call settled it.
    bool reject(std::exception_ptr error) {
        if (_claimed.exchange(true, std::memory_order_acq_rel)) {
            return false;
        }
        _error = std::move(error);
        finish();
        return true;
    }

    /// @return Whether the result has been delivered.
    [[nodiscard]] bool done() const noexcept { return _state.load(std::memory_order_acquire) == kDone; }

    /// @brief Records @p awaiting as the coroutine to resume.
    /// @param awaiting The suspending coroutine.
    /// @return False when the result arrived meanwhile and @p awaiting continues at once.
    [[nodiscard]] bool park(std::coroutine_handle<> awaiting) {
        _continuation = awaiting;
        _target = ::core::async::ResumeTarget::current();
        return _state.exchange(kParked, std::memory_order_acq_rel) != kDone;
    }

    /// @return The value; rethrows the failure.
    T take() {
        if (_error) {
            std::rethrow_exception(_error);
        }
        return std::move(*_value);
    }

private:
    static constexpr int kIdle = 0;
    static constexpr int kParked = 1;
    static constexpr int kDone = 2;

    void finish() {
        if (_state.exchange(kDone, std::memory_order_acq_rel) == kParked) {
            if (_target) {
                _target.submit(::core::async::ParkedWork{.resume = _continuation});
            } else {
                _continuation.resume();
            }
        }
    }

    std::atomic<bool> _claimed{false};
    std::atomic<int> _state{kIdle};
    std::optional<T> _value;
    std::exception_ptr _error;
    std::coroutine_handle<> _continuation;
    ::core::async::ResumeTarget _target;
};

/// @brief Awaits a `Pending`.
/// @tparam T The value type.
template <typename T>
class PendingAwaiter {
public:
    /// @param pending The result to await.
    explicit PendingAwaiter(std::shared_ptr<Pending<T>> pending) noexcept : _pending{std::move(pending)} {}

    /// @return Whether the result is already there.
    [[nodiscard]] bool await_ready() const noexcept { return _pending->done(); }

    /// @param awaiting The suspending coroutine.
    /// @return Whether it stays suspended.
    [[nodiscard]] bool await_suspend(std::coroutine_handle<> awaiting) const { return _pending->park(awaiting); }

    /// @return The value; rethrows the failure.
    T await_resume() const { return _pending->take(); }

private:
    std::shared_ptr<Pending<T>> _pending;
};

/// @brief Rejects a `Pending` when a stop is requested; a callable for `core::async::StopCallback`.
/// @tparam T The value type.
template <typename T>
struct RejectOnStop {
    /// @brief The wait to reject.
    std::shared_ptr<Pending<T>> pending;
    /// @brief Rejects @ref pending with `OperationCancelled`; never throws.
    void operator()() const noexcept {
        try {
            static_cast<void>(pending->reject(std::make_exception_ptr(::core::async::OperationCancelled{})));
        } catch (...) {  // NOLINT(bugprone-empty-catch): a stop callback must not throw; the wait ends otherwise
        }
    }
};

/// @brief What runs `onProcedureIncomplete` on an instance, or null for a model without the hook.
using IncompleteHook = void (*)(::morph::model::detail::IModelHolder&, Incomplete const&);

/// @brief One instance a procedure's attempt names.
struct Lease {
    /// @brief The model's type id.
    std::string typeId;
    /// @brief The key, as `keyToString` writes it; empty for a temporary.
    std::string primary;
    /// @brief A temporary instance, made for this attempt alone.
    bool temporary = false;
    /// @brief The instance's id on its backend.
    ::morph::exec::detail::ModelId mid{};
    /// @brief The instance.
    std::shared_ptr<::morph::model::detail::IModelHolder> holder;
    /// @brief The instance's first-action state when the context created it; null otherwise.
    std::shared_ptr<::morph::backend::detail::HydrationState> created;
    /// @brief What runs `onProcedureIncomplete` on it, or null.
    IncompleteHook incomplete = nullptr;
    /// @brief The directory reference is held.
    bool referenced = false;
    /// @brief The gate is held.
    bool gated = false;
    /// @brief `acquire` handed it out.
    bool acquired = false;
    /// @brief A call on it has not settled.
    std::atomic<bool> busy{false};

    /// @return The name the journal's `touched` gives it.
    [[nodiscard]] std::string touchedName() const { return temporary ? typeId : typeId + "/" + primary; }

    /// @param other Another shared lease.
    /// @return Whether this lease's gate key sorts below @p other's: by type id, then by key, as byte strings.
    [[nodiscard]] bool sortsBelow(Lease const& other) const {
        return std::tie(typeId, primary) < std::tie(other.typeId, other.primary);
    }
};

/// @brief One attempt of a procedure: what it holds, where it stands, and what its calls run under.
///
/// Touched on the procedure's strand, except `phase`, `ended` and each lease's `busy`, which a handle copied out of
/// the procedure may read from anywhere.
struct State {
    /// @brief The backend's side, or null when no backend started the procedure.
    std::shared_ptr<IProcedureHost> host;
    /// @brief The procedure's action type id.
    std::string id;
    /// @brief The session its calls run under.
    ::morph::session::Context session;
    /// @brief The server's origin of the call, if any.
    std::optional<::morph::session::RunOrigin> origin;
    /// @brief The procedure's stop token.
    ::core::async::StopToken token;
    /// @brief Where the attempt stands.
    std::atomic<Phase> phase{Phase::Preparing};
    /// @brief The attempt has ended and released what it held.
    std::atomic<bool> ended{false};
    /// @brief In the order they were first named; owned here so a handle's pointer stays valid.
    std::vector<std::unique_ptr<Lease>> leases;
    /// @brief An `acquire` is taking its leases.
    bool acquiring = false;

    State() = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;
    State(State&&) = delete;
    State& operator=(State&&) = delete;

    /// @brief Gives back what an attempt still holds when it goes without ending: its frame destroyed while
    ///        suspended. An attempt that ended released everything already, and this finds nothing.
    ~State() {
        if (!host) {
            return;
        }
        for (auto const& lease : leases) {
            if (lease->created && (lease->gated || lease->referenced)) {
                lease->created->settle(false);
            }
            try {
                if (lease->gated) {
                    host->strands()->runOnStrand(lease->mid,
                                                 [holder = lease->holder] { holder->actionGate().leave(); });
                }
                if (lease->referenced) {
                    host->releaseShared(lease->mid);
                }
            } catch (...) {  // NOLINT(bugprone-empty-catch): a destructor must not throw; a closed backend frees all
            }
        }
    }
};

/// @brief One instance one `acquire` argument names.
struct Request {
    /// @brief The model's type id.
    std::string typeId;
    /// @brief The key, as `keyToString` writes it; empty for a temporary.
    std::string primary;
    /// @brief A temporary instance, made for this attempt alone.
    bool temporary = false;
    /// @brief Makes the instance when it does not exist yet.
    IProcedureHost::Factory factory;
    /// @brief What runs `onProcedureIncomplete` on it, or null.
    IncompleteHook incomplete = nullptr;
};

/// @brief The request for one `acquire` argument.
/// @tparam M The model type.
/// @param key The argument.
/// @return The request.
/// @throws std::invalid_argument for a keyed model's empty key, which names no shareable instance.
template <typename M>
Request requestFor(AcquireKey<M> const& key) {
    static_assert(!std::same_as<M, Procedures>, "a procedure cannot acquire morph::procedure::Procedures");
    Request request;
    request.typeId = std::string{::morph::model::ModelTraits<M>::typeId()};
    if constexpr (kStateless<M>) {
        static_cast<void>(key);
        request.temporary = true;
    } else {
        request.primary = ::morph::model::keyToString(key);
        if (request.primary.empty()) {
            throw std::invalid_argument{"ProcedureContext::acquire: a keyed instance is not acquired by an empty key"};
        }
    }
    request.factory = [] { return ::morph::model::detail::ModelFactory::create<M>(); };
    if constexpr (IncompleteAware<M>) {
        request.incomplete = [](::morph::model::detail::IModelHolder& holder, Incomplete const& what) {
            holder.template into<M>().onProcedureIncomplete(what);
        };
    }
    return request;
}

/// @brief Throws unless @p state may still acquire.
/// @param state The attempt.
inline void requirePreparing(State const& state) {
    if (state.ended.load()) {
        throw std::logic_error{"ProcedureContext::acquire: the procedure has ended"};
    }
    if (state.phase.load() != Phase::Preparing) {
        throw std::logic_error{"ProcedureContext::acquire: a procedure acquires nothing after its commit point"};
    }
    if (state.token.stop_requested()) {
        throw ::core::async::OperationCancelled{};
    }
}

/// @brief Takes one directory reference for @p lease. Stop-aware: a reference that arrives after a stop is given
///        back.
/// @param state The attempt.
/// @param lease The lease; its fields are set on success.
/// @param factory Makes the instance on a backend that builds it from the model type.
/// @return Completes when the reference is held.
inline ::core::async::Task<void> attach(std::shared_ptr<State> state, Lease* lease, IProcedureHost::Factory factory) {
    auto pending = std::make_shared<Pending<SharedRef>>();
    std::optional<::core::async::StopCallback<RejectOnStop<SharedRef>>> onStop;
    if (state->token.stop_possible()) {
        onStop.emplace(state->token, RejectOnStop<SharedRef>{pending});
    }
    state->host->attachShared(lease->typeId, lease->primary, std::move(factory),
                              [pending, host = state->host](SharedRef ref, std::exception_ptr error) {
                                  if (error) {
                                      static_cast<void>(pending->reject(std::move(error)));
                                      return;
                                  }
                                  auto const mid = ref.mid;
                                  auto const created = ref.created;
                                  if (!pending->resolve(std::move(ref))) {
                                      // Before the release: an attacher of the key queued ahead of it must not be
                                      // handed an instance nobody hydrated.
                                      if (created) {
                                          created->settle(false);
                                      }
                                      host->releaseShared(mid);
                                  }
                              });
    SharedRef ref = co_await PendingAwaiter<SharedRef>{pending};
    lease->mid = ref.mid;
    lease->holder = std::move(ref.holder);
    lease->created = std::move(ref.created);
    lease->referenced = true;
}

/// @brief Takes @p lease's gate if it is free at this moment.
/// @param state The attempt.
/// @param lease The lease, referenced.
/// @return Whether the gate was taken.
inline ::core::async::Task<bool> tryGate(std::shared_ptr<State> state, Lease* lease) {
    auto pending = std::make_shared<Pending<bool>>();
    state->host->strands()->runOnStrand(lease->mid, [holder = lease->holder, pending] {
        static_cast<void>(pending->resolve(holder->actionGate().tryEnter()));
    });
    co_return co_await PendingAwaiter<bool>{pending};
}

/// @brief Waits for @p lease's gate in arrival order, bounded by the acquire timeout and the stop token. A wait that
///        ends without the gate leaves the queue: its entry, when its turn comes, leaves the gate at once.
/// @param state The attempt.
/// @param lease The lease, referenced.
/// @return Completes when the gate is held.
/// @throws ProcedureBusyError on the timeout.
/// @throws core::async::OperationCancelled on a stop.
inline ::core::async::Task<void> waitGate(std::shared_ptr<State> state, Lease* lease) {
    auto pending = std::make_shared<Pending<Unit>>();
    auto const timeouts = state->host->timeouts();
    auto const timeout = state->host->acquireTimeout();
    std::optional<::core::async::StopCallback<RejectOnStop<Unit>>> onStop;
    if (state->token.stop_possible()) {
        onStop.emplace(state->token, RejectOnStop<Unit>{pending});
    }
    auto const timer = timeouts->schedule(timeout, [pending, typeId = lease->typeId, primary = lease->primary] {
        static_cast<void>(pending->reject(std::make_exception_ptr(
            ProcedureBusyError{"procedure: the gate of " + typeId + "/" + primary + " was not free in time"})));
    });
    state->host->strands()->runOnStrand(lease->mid, [holder = lease->holder, pending] {
        holder->actionGate().enter([holder, pending] {
            if (!pending->resolve(Unit{})) {
                holder->actionGate().leave();
            }
        });
    });
    try {
        co_await PendingAwaiter<Unit>{pending};
    } catch (...) {
        timeouts->cancel(timer);
        throw;
    }
    timeouts->cancel(timer);
}

/// @brief Gives back, without waiting, what @p leases from index @p from on hold: the gates, then the directory
///        references, and removes them from the attempt. For an `acquire` that failed part way.
/// @param state The attempt.
/// @param from  The first lease of the failed call.
inline void rollBack(State& state, std::size_t from) {
    for (auto index = from; index < state.leases.size(); ++index) {
        Lease& lease = *state.leases[index];
        // An instance this call created goes unused: settled as failed, so the next attacher gets a fresh one rather
        // than one nobody hydrated.
        if (lease.created) {
            lease.created->settle(false);
        }
        if (lease.gated) {
            state.host->strands()->runOnStrand(lease.mid, [holder = lease.holder] { holder->actionGate().leave(); });
        }
        if (lease.referenced) {
            state.host->releaseShared(lease.mid);
        }
    }
    state.leases.resize(from);
}

/// @brief Marks an attempt as acquiring for as long as one `acquire` runs.
class AcquireTurn {
public:
    /// @brief Takes the attempt's turn.
    /// @param state The attempt; outlives this.
    /// @throws std::logic_error while another `acquire` of the attempt is running.
    explicit AcquireTurn(State& state) : _state{&state} {
        if (std::exchange(state.acquiring, true)) {
            throw std::logic_error{"ProcedureContext::acquire: another acquire of this procedure has not finished"};
        }
    }
    AcquireTurn(AcquireTurn const&) = delete;
    AcquireTurn& operator=(AcquireTurn const&) = delete;
    AcquireTurn(AcquireTurn&&) = delete;
    AcquireTurn& operator=(AcquireTurn&&) = delete;
    /// @brief Gives the turn back.
    ~AcquireTurn() { _state->acquiring = false; }

private:
    State* _state;
};

/// @brief `acquire`'s body: plans the call, checks the limit, then takes each new shared instance's reference and
///        gate in ascending gate-key order, waiting for one above every held gate and only trying one below.
/// @param state    The attempt.
/// @param requests One per argument.
/// @return One lease per argument.
inline ::core::async::Task<std::vector<Lease*>> acquireAll(std::shared_ptr<State> state,
                                                           std::vector<Request> requests) {
    requirePreparing(*state);
    // One at a time: the gate order is planned from the gates held when an acquire starts, and a failed one gives
    // back every lease from its first on, so a second one running beside it would break both.
    AcquireTurn const turn{*state};
    std::vector<Lease*> out(requests.size(), nullptr);
    std::vector<std::size_t> fresh;
    std::vector<std::pair<std::size_t, std::size_t>> repeats;
    for (std::size_t index = 0; index < requests.size(); ++index) {
        Request const& request = requests[index];
        if (request.temporary) {
            fresh.push_back(index);
            continue;
        }
        auto const sameKey = [&request](std::string const& typeId, std::string const& primary) {
            return typeId == request.typeId && primary == request.primary;
        };
        auto const held = std::ranges::find_if(state->leases, [&](auto const& lease) {
            return !lease->temporary && sameKey(lease->typeId, lease->primary);
        });
        if (held != state->leases.end()) {
            out[index] = held->get();
            continue;
        }
        auto const earlier = std::ranges::find_if(fresh, [&](std::size_t other) {
            return !requests[other].temporary && sameKey(requests[other].typeId, requests[other].primary);
        });
        if (earlier != fresh.end()) {
            repeats.emplace_back(index, *earlier);
            continue;
        }
        fresh.push_back(index);
    }
    // Before anything of this call is taken: a refused call holds nothing it named.
    if (state->leases.size() + fresh.size() > kMaxAcquired) {
        throw ProcedureLimitError{"procedure: an attempt holds at most " + std::to_string(kMaxAcquired) +
                                  " instances"};
    }
    std::size_t const first = state->leases.size();
    std::vector<Lease*> shared;
    for (std::size_t const index : fresh) {
        Request& request = requests[index];
        auto lease = std::make_unique<Lease>();
        lease->typeId = std::move(request.typeId);
        lease->primary = std::move(request.primary);
        lease->temporary = request.temporary;
        lease->incomplete = request.incomplete;
        out[index] = lease.get();
        if (!lease->temporary) {
            shared.push_back(lease.get());
        }
        state->leases.push_back(std::move(lease));
    }
    for (auto const& [index, earlier] : repeats) {
        out[index] = out[earlier];
    }
    try {
        for (std::size_t const index : fresh) {
            Lease& lease = *out[index];
            if (lease.temporary) {
                lease.holder = requests[index].factory();
                lease.acquired = true;
            }
        }
        if (!shared.empty() && !state->host) {
            throw std::logic_error{
                "ProcedureContext::acquire: a keyed instance is acquired from the backend a procedure runs on, and "
                "this procedure runs on none"};
        }
        std::ranges::sort(shared, [](Lease const* lhs, Lease const* rhs) { return lhs->sortsBelow(*rhs); });
        for (Lease* lease : shared) {
            auto const index = static_cast<std::size_t>(std::ranges::find(out, lease) - out.begin());
            co_await attach(state, lease, std::move(requests[index].factory));
            bool const below = std::ranges::any_of(
                state->leases, [lease](auto const& other) { return other->gated && lease->sortsBelow(*other); });
            if (below) {
                if (!co_await tryGate(state, lease)) {
                    throw ProcedureConflictError{"procedure: the gate of " + lease->typeId + "/" + lease->primary +
                                                 " sorts below one the procedure holds and was not free"};
                }
            } else {
                co_await waitGate(state, lease);
            }
            lease->gated = true;
            lease->acquired = true;
        }
    } catch (...) {
        rollBack(*state, first);
        throw;
    }
    co_return out;
}

/// @brief Ends an attempt: tells the instances an incomplete procedure left behind, settles the instances it
///        created, releases every gate and directory reference, and destroys the temporaries. The order is the one
///        an ordinary action finishes in: no action sees an instance before its reload, and no attacher meets an
///        instance whose outcome is known but unrecorded.
/// @param state      The attempt.
/// @param succeeded  Whether the attempt succeeded.
/// @param incomplete What the reload hooks are told; empty when the attempt did not throw at or after its commit.
/// @return Completes once every hook has run; the releases are posted.
inline ::core::async::Task<void> finishAttempt(std::shared_ptr<State> state, bool succeeded,
                                               std::optional<Incomplete> incomplete) {
    state->ended.store(true);
    if (incomplete) {
        for (auto const& lease : state->leases) {
            if (!lease->gated || lease->incomplete == nullptr) {
                continue;
            }
            auto pending = std::make_shared<Pending<Unit>>();
            state->host->strands()->runOnStrand(
                lease->mid, [holder = lease->holder, hook = lease->incomplete, what = *incomplete, pending] {
                    try {
                        hook(*holder, what);
                    } catch (const std::exception& error) {
                        ::morph::log::logError("[procedure] {}: onProcedureIncomplete threw: {}", what.procedure,
                                               error.what());
                    } catch (...) {
                        ::morph::log::logError("[procedure] {}: onProcedureIncomplete threw a non-std::exception",
                                               what.procedure);
                    }
                    static_cast<void>(pending->resolve(Unit{}));
                });
            co_await PendingAwaiter<Unit>{pending};
        }
    }
    for (auto const& lease : state->leases) {
        if (lease->created) {
            lease->created->settle(succeeded);
        }
    }
    for (auto const& lease : state->leases) {
        if (lease->gated) {
            state->host->strands()->runOnStrand(lease->mid,
                                                [holder = lease->holder] { holder->actionGate().leave(); });
            lease->gated = false;
        }
        if (lease->referenced) {
            state->host->releaseShared(lease->mid);
            lease->referenced = false;
        }
        if (lease->temporary) {
            lease->holder.reset();
        }
    }
}

/// @brief The instances an attempt acquired, as the journal's `touched` names them.
/// @param state The attempt.
/// @return The names, in the order the instances were first acquired.
inline std::vector<std::string> touchedOf(State const& state) {
    std::vector<std::string> names;
    for (auto const& lease : state.leases) {
        if (lease->acquired) {
            names.push_back(lease->touchedName());
        }
    }
    return names;
}

/// @brief The text of @p error.
/// @param error A thrown exception.
/// @return Its `what()`, or a fixed text for one that is not a `std::exception`.
inline std::string describe(std::exception_ptr const& error) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& exc) {
        return exc.what();
    } catch (...) {
        return "a non-std::exception";
    }
}

/// @param error A thrown exception.
/// @return Whether it is a `ProcedureConflictError`.
inline bool isConflict(std::exception_ptr const& error) {
    try {
        std::rethrow_exception(error);
    } catch (const ProcedureConflictError&) {
        return true;
    } catch (...) {
        return false;
    }
}

/// @brief A random wait in [`kConflictBackoffMin`, `kConflictBackoffMax`], so two procedures that collided do not
///        collide again in lockstep.
/// @return The wait.
inline std::chrono::milliseconds backoff() {
    thread_local std::minstd_rand engine{std::random_device{}()};
    std::uniform_int_distribution<std::chrono::milliseconds::rep> pick{kConflictBackoffMin.count(),
                                                                       kConflictBackoffMax.count()};
    return std::chrono::milliseconds{pick(engine)};
}

/// @brief What a procedure's journal entry carries beyond an action's, and what its backend announces.
struct JournalFacts {
    /// @brief The procedure's action type id.
    std::string procedure;
    /// @brief The instances the last attempt named, as `Lease::touchedName` gives them.
    std::vector<std::string> touched;
    /// @brief How the procedure ended, as its journal entry's `commit` names it (`committed`, `unknown`, ...).
    std::string commit;
    /// @brief Why it did not commit; empty when it did.
    std::string cause;
    /// @brief The shared instances it acquired, as its backend announces them.
    std::vector<::morph::model::detail::AcquiredInstance> acquired;
};

/// @brief The shared instances an attempt acquired, as a change event names them.
/// @param state The attempt.
/// @return One per acquired shared instance, in the order the procedure first named them.
inline std::vector<::morph::model::detail::AcquiredInstance> acquiredOf(State const& state) {
    std::vector<::morph::model::detail::AcquiredInstance> out;
    for (auto const& lease : state.leases) {
        if (lease->acquired && !lease->temporary) {
            out.push_back({.modelType = lease->typeId, .instance = lease->mid.v, .primary = lease->primary});
        }
    }
    return out;
}

/// @brief The function `BRIDGE_REGISTER_PROCEDURE` registered for @p Action; empty for any other type.
/// @tparam Action The action type.
template <typename Action>
struct ProcedureFunction {};

/// @brief Satisfied by an action `BRIDGE_REGISTER_PROCEDURE` registered.
template <typename Action>
concept IsProcedure = requires { ProcedureFunction<Action>::fn; };

/// @brief What @p Action's procedure function returns.
/// @tparam Action The action type.
template <IsProcedure Action>
using ProcedureTask = std::invoke_result_t<decltype(ProcedureFunction<Action>::fn), Action const&, ProcedureContext&>;

/// @brief The result type of @p Action's procedure.
/// @tparam Action The action type.
template <IsProcedure Action>
using ProcedureResult = ::morph::model::HandlerResultT<ProcedureTask<Action>>;

/// @brief Whether @p Action's guard, if any, checks the payload alone.
/// @tparam Action The action type.
/// @return False for a guard that checks against the model.
template <typename Action>
consteval bool guardChecksPayload() {
    if constexpr (::morph::model::DeclaresGuard<Action>) {
        return !::morph::model::detail::GuardChecksInModel<typename Action::guard, Procedures, Action>;
    } else {
        return true;
    }
}

}  // namespace detail

/// @brief One instance a procedure acquired, and the only way to run code on it.
///
/// Copyable; every copy shares the procedure's control block, so a call through a copy that outlived the procedure
/// throws rather than reaching freed memory.
/// @tparam Model The model type.
template <typename Model>
class Acquired {
public:
    /// @brief Runs `fn(model, args...)` on the instance while the procedure holds it: on the instance's strand under
    ///        the procedure's session for a shared instance, inline for a temporary. It runs no validator, guard,
    ///        journal entry or effect.
    ///
    /// Starts at once; the returned task delivers the result or what `fn` threw.
    /// @tparam Fn   Callable invocable with `Model&` and @p Args; must not return a `core::async::Task`.
    /// @tparam Args Argument types, copied into the call.
    /// @param fn   What to run.
    /// @param args Its further arguments.
    /// @return The task that delivers `fn`'s result.
    /// @throws std::logic_error if the procedure has ended, `commit`'s function is running, or the previous call on
    ///         this handle has not settled.
    /// @throws core::async::OperationCancelled before the commit point, once a stop is requested.
    template <typename Fn, typename... Args>
    [[nodiscard]] ::core::async::Task<std::invoke_result_t<Fn&, Model&, Args&...>> call(Fn fn, Args... args) {
        using R = std::invoke_result_t<Fn&, Model&, Args&...>;
        static_assert(!::morph::model::isTaskHandler<R>,
                      "Acquired::call runs synchronous functions only: a suspended call would hold the instance "
                      "for nothing, and the strand restores no session on its resumption");
        detail::State const& state = *_state;
        if (state.ended.load()) {
            throw std::logic_error{"Acquired::call: the procedure has ended"};
        }
        Phase const phase = state.phase.load();
        if (phase == Phase::Committing) {
            throw std::logic_error{"Acquired::call: a procedure calls nothing while its commit runs"};
        }
        if (phase == Phase::Preparing && state.token.stop_requested()) {
            throw ::core::async::OperationCancelled{};
        }
        if (_lease->busy.exchange(true)) {
            throw std::logic_error{"Acquired::call: the previous call on this handle has not settled"};
        }
        using Value = std::conditional_t<std::is_void_v<R>, detail::Unit, R>;
        auto pending = std::make_shared<detail::Pending<Value>>();
        auto run = std::make_shared<std::function<void()>>(
            [fn = std::move(fn), ... args = std::move(args), keep = _state, lease = _lease, pending]() mutable {
                std::exception_ptr error;
                std::optional<Value> value;
                try {
                    auto& model = lease->holder->template into<Model>();
                    if constexpr (std::is_void_v<R>) {
                        std::invoke(fn, model, args...);
                        value.emplace();
                    } else {
                        value.emplace(std::invoke(fn, model, args...));
                    }
                } catch (...) {
                    error = std::current_exception();
                }
                lease->busy.store(false);
                if (!error) {
                    try {
                        static_cast<void>(pending->resolve(std::move(*value)));
                        return;
                    } catch (...) {
                        // The value could not be moved into the call; the procedure is told instead of left waiting.
                        error = std::current_exception();
                    }
                }
                static_cast<void>(pending->reject(std::move(error)));
            });
        if (_lease->temporary) {
            (*run)();
        } else {
            _state->host->strands()->runOnStrand(
                _lease->mid, [run, session = _state->session, origin = _state->origin] {
                    ::morph::session::detail::ScopedContext const scoped{session};
                    ::morph::session::detail::ScopedOrigin const originScope{origin ? &*origin : nullptr};
                    (*run)();
                });
        }
        return awaitCall<R, Value>(std::move(pending));
    }

    /// @brief The instance's key.
    /// @return The key as `keyToString` writes it, or empty for a temporary.
    [[nodiscard]] std::optional<std::string> primary() const {
        return _lease->temporary ? std::nullopt : std::optional<std::string>{_lease->primary};
    }

private:
    friend class ProcedureContext;

    Acquired(std::shared_ptr<detail::State> state, detail::Lease* lease) noexcept
        : _state{std::move(state)}, _lease{lease} {}

    template <typename R, typename Value>
    static ::core::async::Task<R> awaitCall(std::shared_ptr<detail::Pending<Value>> pending) {
        if constexpr (std::is_void_v<R>) {
            co_await detail::PendingAwaiter<Value>{std::move(pending)};
        } else {
            co_return co_await detail::PendingAwaiter<Value>{std::move(pending)};
        }
    }

    std::shared_ptr<detail::State> _state;
    detail::Lease* _lease;
};

/// @brief The live model instances a procedure works on, and its commit point.
///
/// The framework makes one for each attempt and hands it to the procedure by reference; the procedure must not keep
/// it.
class ProcedureContext {
public:
    /// @param state The attempt.
    explicit ProcedureContext(std::shared_ptr<detail::State> state) noexcept : _state{std::move(state)} {}

    /// @brief Acquires @p keys' instances: a shared instance's gate as a lease held until the procedure ends, a
    ///        stateless model's temporary instance with no gate.
    ///
    /// New gates are taken one at a time in ascending gate-key order. One above every gate held is waited for, up to
    /// the acquire timeout; one below a held gate is taken only if it is free now. An instance already held is
    /// returned again and takes nothing.
    ///
    /// The context keeps the handles and returns references to them, so `auto [first, second] = co_await
    /// context.acquire<A, B>(...)` names the context's own handles, which are valid as long as it is. A copy of a
    /// handle may outlive it.
    /// @tparam Models The model types, one per key.
    /// @param keys The keys: `temporary` for a stateless model, the primary key for a keyed one.
    /// @return A reference to one handle per key, in order.
    /// @throws ProcedureLimitError if the attempt would hold more than `kMaxAcquired` instances; nothing is taken.
    /// @throws ProcedureBusyError if a gate was not granted within the acquire timeout.
    /// @throws ProcedureConflictError if a gate below a held one was not free.
    /// @throws core::async::OperationCancelled on a stop.
    /// @throws std::logic_error after the commit point or after the procedure ended.
    template <typename... Models>
    ::core::async::Task<std::tuple<Acquired<Models>&...>> acquire(AcquireKey<Models>... keys) {
        static_assert(sizeof...(Models) > 0, "acquire names at least one model");
        auto state = _state;
        std::vector<detail::Request> requests;
        requests.reserve(sizeof...(Models));
        (requests.push_back(detail::requestFor<Models>(keys)), ...);
        auto leases = co_await detail::acquireAll(state, std::move(requests));
        co_return keep<Models...>(state, leases, std::index_sequence_for<Models...>{});
    }

    /// @brief Marks the commit point: runs @p commit, during which the phase is `Committing`, and sets `Committed`
    ///        once it returns. A throw from @p commit leaves the phase `Committing` and propagates.
    /// @tparam Commit A synchronous callable.
    /// @param commit What makes the procedure's writes durable.
    /// @throws std::logic_error if called twice or after the procedure ended; @p commit is not called.
    template <std::invocable Commit>
    void commit(Commit&& commit) {
        if (_state->ended.load()) {
            throw std::logic_error{"ProcedureContext::commit: the procedure has ended"};
        }
        auto expected = Phase::Preparing;
        if (!_state->phase.compare_exchange_strong(expected, Phase::Committing)) {
            throw std::logic_error{"ProcedureContext::commit: a procedure commits once"};
        }
        std::invoke(std::forward<Commit>(commit));
        _state->phase.store(Phase::Committed);
    }

    /// @return Where the procedure stands relative to its commit point.
    [[nodiscard]] Phase phase() const noexcept { return _state->phase.load(); }

    /// @return The procedure's action id.
    [[nodiscard]] std::string_view id() const noexcept { return _state->id; }

private:
    // References, not the handles themselves: when the `co_await` of `auto [first, second] = co_await acquire(...)`
    // throws, the code gcc 15 makes destroys the tuple although it was never made. Destroying a tuple of references
    // does nothing.
    template <typename... Models, std::size_t... Index>
    std::tuple<Acquired<Models>&...> keep(std::shared_ptr<detail::State> const& state,
                                          std::vector<detail::Lease*> const& leases,
                                          std::index_sequence<Index...> /*indices*/) {
        auto handles = std::make_shared<std::tuple<Acquired<Models>...>>(Acquired<Models>{state, leases[Index]}...);
        _handles.push_back(handles);
        return std::tie(std::get<Index>(*handles)...);
    }

    std::shared_ptr<detail::State> _state;
    // What each `acquire` returned references to. Kept here and not in the state, which every handle owns.
    std::vector<std::shared_ptr<void>> _handles;
};

namespace detail {

/// @brief Runs @p Action's procedure function on @p action until it succeeds, fails, or ends in a conflict for the
///        last time; records the journal facts of the last attempt on @p self.
/// @tparam Action The action type.
/// @param self    The host model.
/// @param action  The decoded action; every attempt reads it.
/// @param host    The backend's side, or null when no backend started the procedure.
/// @param session The session the procedure runs under.
/// @param origin  The server's origin of the call, if any.
/// @return The procedure's result.
template <typename Action>
::core::async::Task<ProcedureResult<Action>> runProcedure(Procedures& self, Action action,
                                                          std::shared_ptr<IProcedureHost> host,
                                                          ::morph::session::Context session,
                                                          std::optional<::morph::session::RunOrigin> origin);

}  // namespace detail

/// @brief The framework model every procedure is an action of, with type id `morph.Procedures`. It keeps no state
///        but the journal facts of the procedure it last ran.
///
/// A client calls a procedure through a handler of this model: `BridgeHandler<Procedures>`. Each handler binds one
/// private instance, whose gate runs the procedures sent through it one after another.
struct Procedures {
    /// @brief Runs @p action's procedure.
    /// @tparam Action An action `BRIDGE_REGISTER_PROCEDURE` registered.
    /// @param action The decoded, validated and guarded action.
    /// @return The procedure's result.
    template <detail::IsProcedure Action>
    ::core::async::Task<detail::ProcedureResult<Action>> execute(Action action) {
        std::optional<::morph::session::RunOrigin> origin;
        if (auto const* current = ::morph::session::currentOrigin()) {
            origin = *current;
        }
        ::morph::session::Context session;
        if (auto const* current = ::morph::session::current()) {
            session = *current;
        }
        _facts.reset();
        return detail::runProcedure<Action>(*this, std::move(action), detail::currentHost(), std::move(session),
                                            std::move(origin));
    }

    /// @brief Fills @p entry's `touched` and `commit` from the procedure this instance last ran, and records a
    ///        throw after the commit point as `Succeeded` with its cause, since the procedure's writes stand.
    /// @param entry The entry about to be appended.
    void decorateLogEntry(::morph::journal::LogEntry& entry) {
        if (!_facts || entry.actionType != _facts->procedure) {
            return;
        }
        entry.touched = _facts->touched;
        entry.commit = _facts->commit;
        if (_facts->commit == "committed") {
            entry.outcome = ::morph::journal::Outcome::Succeeded;
            entry.result.clear();
            entry.error = _facts->cause;
        }
    }

    /// @brief Hands the backend what the procedure this instance last ran acquired and where it stood, and forgets
    ///        it, so nothing of it reaches a later entry: a backend takes it once each execute has finished.
    /// @return The report, or empty when no procedure ran since the last take.
    [[nodiscard]] std::optional<::morph::model::detail::ProcedureReport> takeProcedureReport() {
        if (!_facts) {
            return std::nullopt;
        }
        ::morph::model::detail::ProcedureReport report{.acquired = std::move(_facts->acquired),
                                                       .commit = std::move(_facts->commit)};
        _facts.reset();
        return report;
    }

    /// @brief Records what the journal entry of the procedure now ending carries. Called by the procedure's runner.
    /// @param facts The facts.
    void recordFacts(detail::JournalFacts facts) { _facts = std::move(facts); }

private:
    std::optional<detail::JournalFacts> _facts;
};

/// @cond detail
namespace detail {

template <typename Action>
::core::async::Task<ProcedureResult<Action>> runProcedure(Procedures& self, Action action,
                                                          std::shared_ptr<IProcedureHost> host,
                                                          ::morph::session::Context session,
                                                          std::optional<::morph::session::RunOrigin> origin) {
    using R = ProcedureResult<Action>;
    auto const token = co_await ::core::async::thisCoroStopToken();
    std::string const id{::morph::model::ActionTraits<Action>::typeId()};
    for (int attempt = 1;; ++attempt) {
        auto state = std::make_shared<State>();
        state->host = host;
        state->id = id;
        state->session = session;
        state->origin = origin;
        state->token = token;
        ProcedureContext context{state};
        std::optional<R> result;
        std::exception_ptr error;
        try {
            result.emplace(co_await ProcedureFunction<Action>::fn(std::as_const(action), context));
        } catch (...) {
            error = std::current_exception();
        }
        Phase const phase = state->phase.load();
        std::optional<Incomplete> incomplete;
        std::string commit;
        std::string cause;
        if (error) {
            switch (phase) {
                case Phase::Preparing:
                    break;
                case Phase::Committing:
                    cause = describe(error);
                    commit = "unknown";
                    incomplete = Incomplete{.procedure = id, .phase = phase, .cause = cause};
                    break;
                case Phase::Committed:
                    cause = describe(error);
                    commit = "committed";
                    incomplete = Incomplete{.procedure = id, .phase = phase, .cause = cause};
                    error = std::make_exception_ptr(ProcedureApplyError{cause});
                    break;
                default:  // -Wswitch-default only: every Phase is listed above
                    break;
            }
        }
        co_await finishAttempt(state, error == nullptr, std::move(incomplete));
        self.recordFacts(JournalFacts{.procedure = id,
                                      .touched = touchedOf(*state),
                                      .commit = commit,
                                      .cause = std::move(cause),
                                      .acquired = acquiredOf(*state)});
        bool const retry = error && phase == Phase::Preparing && attempt < kConflictAttempts && isConflict(error);
        if (!retry) {
            if (error) {
                std::rethrow_exception(error);
            }
            co_return std::move(*result);
        }
        if (host) {
            auto const timeouts = host->timeouts();
            co_await ::morph::async::delay(*timeouts, backoff());
        }
    }
}

}  // namespace detail
/// @endcond

}  // namespace morph::procedure

BRIDGE_REGISTER_MODEL(morph::procedure::Procedures, "morph.Procedures")

/// @brief Registers @p FN as the procedure for action @p A, under the id @p NAME: an action of
///        `morph::procedure::Procedures` whose handler runs @p FN with a fresh `ProcedureContext` for each attempt.
///
/// @p FN is `core::async::Task<R>(A const&, morph::procedure::ProcedureContext&)`. @p A and `R` are ordinary action
/// types: a validator, a payload guard, records in the result, effects and a schema all apply. Used at global
/// namespace scope, once per action, in the translation unit that defines @p FN.
/// @param A    The action type.
/// @param FN   The procedure function.
/// @param NAME String literal used as the action id.
// clang-format off -- public macro surface; see CONTRIBUTING.md, "Formatting/linting".
#define BRIDGE_REGISTER_PROCEDURE(A, FN, NAME)                                                               \
    template <>                                                                                              \
    struct morph::procedure::detail::ProcedureFunction<A> {                                                  \
        static constexpr auto fn = &FN;                                                                      \
    };                                                                                                       \
    static_assert(::morph::model::isTaskHandler<::morph::procedure::detail::ProcedureTask<A>>,               \
                  "a procedure is a coroutine: its function returns core::async::Task<R>");                  \
    static_assert(!std::is_void_v<::morph::procedure::detail::ProcedureResult<A>>,                           \
                  "a procedure returns a result, as an action does");                                        \
    static_assert(::morph::procedure::detail::guardChecksPayload<A>(),                                       \
                  "a procedure's guard checks the payload alone: the host holds nothing a rule could read"); \
    BRIDGE_REGISTER_ACTION_4(morph::procedure::Procedures, A, NAME, ::morph::model::Loggable::Yes)           \
    BRIDGE_DETAIL_REGISTER_PROCEDURE_ID(A)
// clang-format on

/// @cond detail
// Each translation unit that registers a procedure records its id, which is the point, so the unnamed namespace in
// a header and its static initialiser are suppressed here, once.
// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp,misc-anonymous-namespace-in-header,cert-dcl59-cpp)
#ifdef MORPH_CLIENT_ONLY
#define BRIDGE_DETAIL_REGISTER_PROCEDURE_ID(A)
#else
#define BRIDGE_DETAIL_REGISTER_PROCEDURE_ID(A)                                          \
    namespace {                                                                         \
    [[maybe_unused]] const bool BRIDGE_DETAIL_CAT(bridge_procedure_reg_, __COUNTER__) = \
        morph::effects::detail::registerProcedureActionOnce<A>();                       \
    }
#endif
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp,misc-anonymous-namespace-in-header,cert-dcl59-cpp)
/// @endcond

/// @brief The client's form of `BRIDGE_REGISTER_PROCEDURE`, for a build that calls a procedure and does not run it:
///        names @p A as an action of `morph::procedure::Procedures` with the result @p RESULT, without the
///        procedure's function, which only the server links.
///
/// Under `MORPH_CLIENT_ONLY` it registers nothing the server side needs; a client then calls the procedure through
/// `BridgeHandler<morph::procedure::Procedures>` like any action. @p RESULT must be the type the server's procedure
/// function produces, as for `BRIDGE_REGISTER_ACTION_FOR_CLIENT`.
/// @param A      The action type.
/// @param RESULT The procedure's result type.
/// @param NAME   String literal used as the action id; the server's registration uses the same.
// clang-format off -- public macro surface; see CONTRIBUTING.md, "Formatting/linting".
#define BRIDGE_REGISTER_PROCEDURE_FOR_CLIENT(A, RESULT, NAME) \
    BRIDGE_REGISTER_ACTION_FOR_CLIENT_5(morph::procedure::Procedures, A, RESULT, NAME, ::morph::model::Loggable::Yes)
// clang-format on
