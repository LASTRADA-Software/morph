// SPDX-License-Identifier: Apache-2.0
//
// docs/spec/core/procedures.md: one server-side operation over several model
// instances, called as an action of morph::procedure::Procedures, run on
// LocalBackend and behind RemoteServer.

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/async/Cancellation.hpp>
#include <core/async/StopToken.hpp>
#include <core/async/SyncRun.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/async/WhenAll.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <latch>
#include <map>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/connection_writer.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/model_key.hpp>
#include <morph/core/procedure.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/journal/action_log_json.hpp>
#include <morph/journal/journal.hpp>
#include <morph/session/session.hpp>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "test_support.hpp"

using namespace std::chrono_literals;

// A named namespace, not an anonymous one: glaze's reflection cannot name a type with internal linkage under MSVC.
namespace proc_test {

using morph::procedure::Acquired;
using morph::procedure::Incomplete;
using morph::procedure::Phase;
using morph::procedure::ProcedureContext;

struct PtAccount;

/// What the models and procedures below report to the test that drives them.
struct Probe {
    std::mutex mtx;
    std::vector<std::string> order;
    std::vector<Phase> hooks;
    std::atomic<int> attempts{0};
    std::atomic<int> bodies{0};
    std::atomic<int> constructed{0};
    std::atomic<int> destroyed{0};
    std::atomic<bool> holding{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> go{false};
    std::atomic<int> inCalc{0};
    /// What `PtHold` awaits; the test settles it through `releaseHold`.
    std::optional<morph::async::Completion<int>> held;
    std::optional<morph::async::Completion<int>::Promise> releaseHold;
    /// What a procedure that pauses awaits; the test settles it through `releasePause`.
    std::optional<morph::async::Completion<int>> pause;
    std::optional<morph::async::Completion<int>::Promise> releasePause;
    std::optional<Acquired<PtAccount>> kept;

    void note(std::string entry) {
        std::scoped_lock const lock{mtx};
        order.push_back(std::move(entry));
    }
    std::vector<std::string> notes() {
        std::scoped_lock const lock{mtx};
        return order;
    }
    void hook(Phase phase) {
        std::scoped_lock const lock{mtx};
        hooks.push_back(phase);
        order.emplace_back("hook");
    }
};

inline Probe& probe() {
    static Probe instance;
    return instance;
}

/// Drops what the probe holds of the executor a test is about to destroy.
inline void clear() {
    auto& state = probe();
    state.kept.reset();
    state.held.reset();
    state.releaseHold.reset();
    state.pause.reset();
    state.releasePause.reset();
}

inline void reset(morph::exec::IExecutor* exec) {
    auto& state = probe();
    {
        std::scoped_lock const lock{state.mtx};
        state.order.clear();
        state.hooks.clear();
    }
    state.attempts = 0;
    state.bodies = 0;
    state.constructed = 0;
    state.destroyed = 0;
    state.holding = false;
    state.paused = false;
    state.go = false;
    state.inCalc = 0;
    state.kept.reset();
    auto [held, release] = morph::async::Completion<int>::makeSettleable(exec);
    state.held.emplace(std::move(held));
    state.releaseHold.emplace(std::move(release));
    auto [pause, releasePause] = morph::async::Completion<int>::makeSettleable(exec);
    state.pause.emplace(std::move(pause));
    state.releasePause.emplace(std::move(releasePause));
}

// ── The models a procedure acquires ──────────────────────────────────────────

struct PtDeposit {
    std::int64_t id = 0;
    std::int64_t amount = 0;
};
struct PtHold {
    std::int64_t id = 0;
};
struct PtSpin {
    std::int64_t id = 0;
};
struct PtCount {
    std::int64_t id = 0;
};

/// A keyed account whose balance lives in the instance; the probe counts the accounts made and gone.
struct PtAccount {
    std::int64_t balance = 0;
    int serial = probe().constructed.fetch_add(1);

    PtAccount() = default;
    PtAccount(const PtAccount& other) : balance{other.balance} {}
    PtAccount& operator=(const PtAccount& other) = default;
    PtAccount(PtAccount&&) = delete;
    PtAccount& operator=(PtAccount&&) = delete;
    ~PtAccount() { probe().destroyed.fetch_add(1); }

    std::int64_t execute(const PtDeposit& deposit) {
        balance += deposit.amount;
        probe().note("deposit " + std::to_string(deposit.id));
        return balance;
    }

    // Holds the instance's gate until the test releases it.
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    core::async::Task<std::int64_t> execute(PtHold hold) {
        auto pending = std::move(*probe().held);
        probe().holding = true;
        co_await std::move(pending);
        probe().note("hold-end");
        co_return hold.id;
    }

    // Holds the instance's gate, on its strand, until the test sets `go`: unlike `PtHold` no stop ends it, so it
    // outlasts an executeTimeout.
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    std::int64_t execute(const PtSpin& spin) {
        probe().holding = true;
        auto const deadline = std::chrono::steady_clock::now() + 10s;
        while (!probe().go.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return spin.id;
    }

    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    void onProcedureIncomplete(const Incomplete& what) { probe().hook(what.phase); }
};

/// A second keyed model, with no `onProcedureIncomplete`: one key names one instance of each model.
struct PtVault {
    std::int64_t coins = 0;
    [[nodiscard]] std::int64_t execute(const PtCount& /*count*/) const { return coins; }
};

/// A model that keeps no state: a procedure gets a temporary instance of it.
struct PtCalc {
    int factor = 2;
};

/// The name of a room; a keyed action.
struct PtNamed {
    std::string name;
};

/// Keyed by a string, whose empty value names no instance.
struct PtRoom {
    int guests = 0;
    [[nodiscard]] int execute(const PtNamed& /*named*/) const { return guests; }
};

}  // namespace proc_test

// NOLINTBEGIN(misc-use-internal-linkage)
template <>
struct morph::model::ModelFacts<proc_test::PtCalc> {
    static constexpr bool stateless = true;
};

BRIDGE_REGISTER_MODEL(proc_test::PtAccount, "PT_Account")
BRIDGE_REGISTER_ACTION(proc_test::PtAccount, proc_test::PtDeposit, "PT_Deposit")
BRIDGE_REGISTER_ACTION(proc_test::PtAccount, proc_test::PtHold, "PT_Hold")
BRIDGE_MODEL_KEY(proc_test::PtAccount, proc_test::PtDeposit, &proc_test::PtDeposit::id);
BRIDGE_KEY_FROM(proc_test::PtHold, &proc_test::PtHold::id);
BRIDGE_REGISTER_ACTION(proc_test::PtAccount, proc_test::PtSpin, "PT_Spin")
BRIDGE_KEY_FROM(proc_test::PtSpin, &proc_test::PtSpin::id);
BRIDGE_REGISTER_MODEL(proc_test::PtCalc, "PT_Calc")
BRIDGE_REGISTER_MODEL(proc_test::PtVault, "PT_Vault")
BRIDGE_REGISTER_ACTION(proc_test::PtVault, proc_test::PtCount, "PT_Count")
BRIDGE_MODEL_KEY(proc_test::PtVault, proc_test::PtCount, &proc_test::PtCount::id);
BRIDGE_REGISTER_MODEL(proc_test::PtRoom, "PT_Room")
BRIDGE_REGISTER_ACTION(proc_test::PtRoom, proc_test::PtNamed, "PT_Named")
BRIDGE_MODEL_KEY(proc_test::PtRoom, proc_test::PtNamed, &proc_test::PtNamed::name);
// NOLINTEND(misc-use-internal-linkage)

namespace proc_test {

// ── Procedures ───────────────────────────────────────────────────────────────

struct PtBalances {
    std::int64_t from = 0;
    std::int64_t to = 0;
};
struct PtFlags {
    bool first = false;
    bool second = false;
};

struct PtTransfer {
    std::int64_t from = 0;
    std::int64_t to = 0;
    std::int64_t amount = 0;
};
struct PtOrdered {
    std::int64_t first = 0;
    std::int64_t second = 0;
};
struct PtAfterCommit {
    std::int64_t id = 0;
};
struct PtMany {
    std::int64_t base = 0;
};
struct PtFail {
    std::int64_t id = 0;
    int where = 0;
};
struct PtFlaky {
    int conflicts = 0;
    bool afterCommit = false;
};
struct PtTemps {
    int unused = 0;
};
struct PtTogether {
    int unused = 0;
};
struct PtKeep {
    std::int64_t id = 0;
};
struct PtOverlap {
    std::int64_t id = 0;
};
struct PtBetween {
    std::int64_t id = 0;
};
struct PtSlow {
    int tag = 0;
};
struct PtCommitPause {
    std::int64_t id = 0;
};
struct PtMixed {
    std::int64_t id = 0;
};

/// A call's result that cannot be moved into the reply.
struct PtUnmovable {
    PtUnmovable() = default;
    PtUnmovable(const PtUnmovable&) = delete;
    PtUnmovable& operator=(const PtUnmovable&) = delete;
    // NOLINTNEXTLINE(performance-noexcept-move-constructor,cppcoreguidelines-noexcept-move-operations,bugprone-exception-escape)
    PtUnmovable(PtUnmovable&& /*other*/) { throw std::runtime_error{"the result will not move"}; }
    PtUnmovable& operator=(PtUnmovable&&) = delete;
    ~PtUnmovable() = default;
};

/// Acquires the same account from two procedures' branches at once.
struct PtSideBySide {
    std::int64_t id = 0;
};

/// Calls a model whose result does not move out of it.
struct PtThrowingResult {
    std::int64_t id = 0;
};

/// Acquires a room by a key that may name none.
struct PtFree {
    std::string key;
};

struct PtGuarded;
struct PtRefuseAll {
    static void check(const PtGuarded& /*action*/) { throw std::runtime_error{"refused by the guard"}; }
};
struct PtGuarded {
    using guard = PtRefuseAll;
    int unused = 0;
};

inline std::int64_t add(PtAccount& account, std::int64_t amount) {
    account.balance += amount;
    return account.balance;
}

// A procedure's signature is fixed: the action and the context by reference, both owned by the runner for as long as
// the coroutine runs.
// NOLINTBEGIN(cppcoreguidelines-avoid-reference-coroutine-parameters)
inline core::async::Task<PtBalances> transfer(const PtTransfer& action, ProcedureContext& context) {
    probe().attempts.fetch_add(1);
    auto [from, to] = co_await context.acquire<PtAccount, PtAccount>(action.from, action.to);
    std::int64_t const fromBalance = co_await from.call(add, -action.amount);
    std::int64_t const toBalance = co_await to.call(add, action.amount);
    co_return PtBalances{.from = fromBalance, .to = toBalance};
}

inline core::async::Task<int> ordered(const PtOrdered& action, ProcedureContext& context) {
    probe().attempts.fetch_add(1);
    auto [first] = co_await context.acquire<PtAccount>(action.first);
    auto [second] = co_await context.acquire<PtAccount>(action.second);
    co_await first.call(add, 1);
    co_await second.call(add, 1);
    co_return 1;
}

inline core::async::Task<PtFlags> afterCommit(const PtAfterCommit& action, ProcedureContext& context) {
    auto [account] = co_await context.acquire<PtAccount>(action.id);
    context.commit([] {});
    PtFlags flags;
    try {
        static_cast<void>(co_await context.acquire<PtAccount>(action.id + 1));
    } catch (const std::logic_error&) {
        flags.first = true;
    }
    try {
        context.commit([] {});
    } catch (const std::logic_error&) {
        flags.second = true;
    }
    co_await account.call(add, 1);
    co_return flags;
}

inline core::async::Task<PtFlags> many(const PtMany& action, ProcedureContext& context) {
    // One key twice is one lease: 1 + 15 = 16 instances.
    // The handles can also stay in a variable and be unpacked from it.
    auto acquired = co_await context.acquire<PtAccount, PtAccount>(action.base, action.base);
    auto& [same, again] = acquired;
    // One await per statement: the operands of one expression may both start before either is awaited, and the two
    // handles share one lease, which takes one call at a time.
    PtAccount const* const first = co_await same.call([](PtAccount& account) { return &account; });
    PtAccount const* const second = co_await again.call([](PtAccount& account) { return &account; });
    bool const oneInstance = first == second;
    for (std::int64_t offset = 1; offset < 16; ++offset) {
        static_cast<void>(co_await context.acquire<PtAccount>(action.base + offset));
    }
    // Already held: takes nothing more.
    static_cast<void>(co_await context.acquire<PtAccount>(action.base));
    int const before = probe().constructed.load();
    PtFlags flags;
    try {
        static_cast<void>(co_await context.acquire<PtAccount, PtAccount>(action.base + 100, action.base + 101));
    } catch (const morph::procedure::ProcedureLimitError&) {
        flags.first = true;
    }
    flags.second = oneInstance && probe().constructed.load() == before;
    co_return flags;
}

inline core::async::Task<int> fail(const PtFail& action, ProcedureContext& context) {
    auto [account] = co_await context.acquire<PtAccount>(action.id);
    co_await account.call(add, 5);
    if (action.where == 0) {
        throw std::runtime_error{"prepare broke"};
    }
    if (action.where == 1) {
        context.commit([] { throw std::runtime_error{"commit broke"}; });
    }
    context.commit([] {});
    probe().paused = true;
    auto pending = std::move(*probe().pause);
    co_await std::move(pending);
    if (action.where == 2) {
        throw std::runtime_error{"apply broke"};
    }
    co_return 0;
}

inline core::async::Task<int> flaky(const PtFlaky& action, ProcedureContext& context) {
    int const attempt = probe().attempts.fetch_add(1) + 1;
    if (action.afterCommit) {
        context.commit([] {});
        throw morph::procedure::ProcedureConflictError{"a conflict after the commit"};
    }
    if (attempt <= action.conflicts) {
        throw morph::procedure::ProcedureConflictError{"a conflict that clears"};
    }
    co_return attempt;
}

inline core::async::Task<int> temps(const PtTemps& /*action*/, ProcedureContext& context) {
    auto [first, second] =
        co_await context.acquire<PtCalc, PtCalc>(morph::procedure::temporary, morph::procedure::temporary);
    auto const* one = co_await first.call([](PtCalc& calc) { return &calc; });
    auto const* two = co_await second.call([](PtCalc& calc) { return &calc; });
    co_return one != two && !first.primary().has_value() ? 1 : 0;
}

inline core::async::Task<int> together(const PtTogether& /*action*/, ProcedureContext& context) {
    auto [calc] = co_await context.acquire<PtCalc>(morph::procedure::temporary);
    co_return co_await calc.call([](PtCalc& /*model*/) {
        probe().inCalc.fetch_add(1);
        auto const deadline = std::chrono::steady_clock::now() + 10s;
        while (probe().inCalc.load() < 2 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return probe().inCalc.load() >= 2 ? 1 : 0;
    });
}

inline core::async::Task<int> keep(const PtKeep& action, ProcedureContext& context) {
    auto [account] = co_await context.acquire<PtAccount>(action.id);
    probe().kept.emplace(account);
    co_return 1;
}

inline core::async::Task<int> overlap(const PtOverlap& action, ProcedureContext& context) {
    auto [account] = co_await context.acquire<PtAccount>(action.id);
    auto first = account.call([](PtAccount& /*model*/) {
        while (!probe().go.load()) {
            std::this_thread::yield();
        }
        return 1;
    });
    bool refused = false;
    try {
        static_cast<void>(account.call([](PtAccount& /*model*/) { return 2; }));
    } catch (const std::logic_error&) {
        refused = true;
    }
    probe().go = true;
    co_await std::move(first);
    co_return refused ? 1 : 0;
}

inline core::async::Task<std::int64_t> between(const PtBetween& action, ProcedureContext& context) {
    auto [account] = co_await context.acquire<PtAccount>(action.id);
    co_await account.call(add, 5);
    probe().paused = true;
    auto pending = std::move(*probe().pause);
    co_await std::move(pending);
    co_return co_await account.call(add, 7);
}

inline core::async::Task<int> slow(const PtSlow& action, ProcedureContext& /*context*/) {
    probe().note("start " + std::to_string(action.tag));
    if (action.tag == 1) {
        auto pending = std::move(*probe().pause);
        co_await std::move(pending);
    }
    probe().note("end " + std::to_string(action.tag));
    co_return action.tag;
}

inline core::async::Task<std::int64_t> commitPause(const PtCommitPause& action, ProcedureContext& context) {
    auto [account] = co_await context.acquire<PtAccount>(action.id);
    co_await account.call(add, 5);
    context.commit([] {});
    // The stop arrives while this call runs; the calls after the commit point run all the same.
    co_await account.call([](PtAccount& model) {
        probe().paused = true;
        auto const deadline = std::chrono::steady_clock::now() + 10s;
        while (!probe().go.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return add(model, 7);
    });
    co_return co_await account.call(add, 1);
}

inline core::async::Task<int> mixed(const PtMixed& action, ProcedureContext& context) {
    auto [calc, account, vault, again] = co_await context.acquire<PtCalc, PtAccount, PtVault, PtAccount>(
        morph::procedure::temporary, action.id, action.id, action.id);
    auto [held] = co_await context.acquire<PtAccount>(action.id);
    probe().note("key " + account.primary().value_or("none") + " " + vault.primary().value_or("none"));
    co_await account.call(add, 5);
    co_await vault.call([](PtVault& model) { model.coins = 1; });
    probe().note("balance " + std::to_string(co_await held.call(add, 0)));
    try {
        co_await again.call([](PtAccount& /*model*/) { throw std::runtime_error{"the call broke"}; });
    } catch (const std::runtime_error& error) {
        probe().note(error.what());
    }
    context.commit([&] {
        try {
            static_cast<void>(calc.call([](PtCalc& /*model*/) { return 1; }));
        } catch (const std::logic_error&) {
            probe().note("refused in commit");
        }
    });
    co_await account.call([](PtAccount& /*model*/) {
        auto const* origin = morph::session::currentOrigin();
        probe().note("origin " + (origin == nullptr ? std::string{"none"} : origin->kind));
    });
    if (action.id != 0) {
        throw std::runtime_error{"apply broke"};
    }
    co_return 0;
}

inline core::async::Task<int> guarded(const PtGuarded& /*action*/, ProcedureContext& /*context*/) {
    probe().bodies.fetch_add(1);
    co_return 1;
}

inline core::async::Task<void> takeOne(ProcedureContext& context, std::int64_t id, std::optional<bool>& refused) {
    try {
        auto [account] = co_await context.acquire<PtAccount>(id);
        co_await account.call(add, 1);
        refused = false;
    } catch (const std::logic_error&) {
        refused = true;
        probe().note("refused");
    }
}

inline core::async::Task<PtFlags> sideBySide(const PtSideBySide& action, ProcedureContext& context) {
    std::optional<bool> first;
    std::optional<bool> second;
    co_await core::async::whenAll(takeOne(context, action.id, first), takeOne(context, action.id, second));
    // The one that was refused may ask again now.
    std::optional<bool> third;
    co_await takeOne(context, action.id, third);
    co_return PtFlags{.first = first == false && second == true, .second = third == false};
}

inline core::async::Task<int> throwingResult(const PtThrowingResult& action, ProcedureContext& context) {
    auto [account] = co_await context.acquire<PtAccount>(action.id);
    co_await account.call([](PtAccount& /*model*/) { return PtUnmovable{}; });
    co_return 1;
}

inline core::async::Task<int> freeKey(const PtFree& action, ProcedureContext& context) {
    static_cast<void>(co_await context.acquire<PtRoom>(action.key));
    co_return 1;
}

inline core::async::Task<int> unpackTemporaries(ProcedureContext& context) {
    auto [first, second] =
        co_await context.acquire<PtCalc, PtCalc>(morph::procedure::temporary, morph::procedure::temporary);
    int const one = co_await first.call([](PtCalc& calc) { return calc.factor; });
    co_return one + co_await second.call([](PtCalc& calc) { return calc.factor; });
}
// NOLINTEND(cppcoreguidelines-avoid-reference-coroutine-parameters)

/// The `Index`th of a list of different model types.
template <std::size_t Index>
struct PtNth {};

template <std::size_t>
using PtCalcAt = PtCalc;

/// Whether `acquire` takes this many models.
template <std::size_t... Index>
consteval bool acquiresCalcs(std::index_sequence<Index...> /*models*/) {
    return requires(ProcedureContext& context) {
        context.template acquire<PtCalcAt<Index>...>((static_cast<void>(Index), morph::procedure::temporary)...);
    };
}

template <typename Handles>
concept TupleLike = requires { std::tuple_size<Handles>::value; };

/// Whether the handles of this many models are the struct's members, in order, with nothing beside them, and the
/// struct is not one that is unpacked through `std::tuple_size`.
template <std::size_t... Index>
consteval bool holdsHandlesInOrder(std::index_sequence<Index...> /*models*/) {
    using Handles = morph::procedure::AcquiredHandles<PtNth<Index>...>;
    return std::is_aggregate_v<Handles> && !TupleLike<Handles> &&
           sizeof(Handles) == sizeof...(Index) * sizeof(Acquired<PtCalc>) &&
           requires { Handles{std::declval<Acquired<PtNth<Index>>>()...}; };
}

}  // namespace proc_test

// NOLINTBEGIN(misc-use-internal-linkage)
BRIDGE_REGISTER_PROCEDURE(proc_test::PtSideBySide, proc_test::sideBySide, "PT_SideBySide")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtThrowingResult, proc_test::throwingResult, "PT_ThrowingResult")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtFree, proc_test::freeKey, "PT_Free")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtTransfer, proc_test::transfer, "PT_Transfer")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtOrdered, proc_test::ordered, "PT_Ordered")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtAfterCommit, proc_test::afterCommit, "PT_AfterCommit")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtMany, proc_test::many, "PT_Many")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtFail, proc_test::fail, "PT_Fail")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtFlaky, proc_test::flaky, "PT_Flaky")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtTemps, proc_test::temps, "PT_Temps")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtTogether, proc_test::together, "PT_Together")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtKeep, proc_test::keep, "PT_Keep")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtOverlap, proc_test::overlap, "PT_Overlap")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtBetween, proc_test::between, "PT_Between")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtSlow, proc_test::slow, "PT_Slow")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtGuarded, proc_test::guarded, "PT_Guarded")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtCommitPause, proc_test::commitPause, "PT_CommitPause")
BRIDGE_REGISTER_PROCEDURE(proc_test::PtMixed, proc_test::mixed, "PT_Mixed")
BRIDGE_REGISTER_EFFECTS(proc_test::PtTransfer, morph::effects::changesInstanceOf<proc_test::PtAccount>)
BRIDGE_REGISTER_EFFECTS(proc_test::PtFail, morph::effects::changesInstanceOf<proc_test::PtAccount>)
// NOLINTEND(misc-use-internal-linkage)

namespace {

using morph::bridge::AllowShared;
using morph::bridge::Bridge;
using morph::bridge::BridgeHandler;
using morph::procedure::Phase;
using morph::procedure::Procedures;
using proc_test::probe;

template <typename Pred>
[[nodiscard]] bool pumpUntil(morph::exec::MainThreadExecutor& exec, Pred pred) {
    return morph::testing::pumpOwnerUntil(exec, pred);
}

void pumpFor(morph::exec::MainThreadExecutor& exec, std::chrono::milliseconds span) {
    auto const until = std::chrono::steady_clock::now() + span;
    while (std::chrono::steady_clock::now() < until) {
        exec.runFor(1ms);
    }
}

/// The settled outcome of one call, filled on the owner.
template <typename T>
struct Outcome {
    std::optional<T> value;
    std::exception_ptr error;
    [[nodiscard]] bool done() const { return value.has_value() || error != nullptr; }
};

template <typename T>
std::shared_ptr<Outcome<T>> watch(morph::async::Completion<T> completion) {
    auto outcome = std::make_shared<Outcome<T>>();
    std::move(completion)
        .then([outcome](T value) { outcome->value.emplace(std::move(value)); })
        .onError([outcome](const std::exception_ptr& error) { outcome->error = error; });
    return outcome;
}

template <typename T>
T valueOf(morph::exec::MainThreadExecutor& exec, morph::async::Completion<T> completion) {
    auto const outcome = watch(std::move(completion));
    REQUIRE(pumpUntil(exec, [&] { return outcome->done(); }));
    if (outcome->error) {
        std::rethrow_exception(outcome->error);
    }
    return *outcome->value;
}

template <typename Error>
[[nodiscard]] bool holds(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const Error&) {
        return true;
    } catch (...) {
        return false;
    }
}

/// A local bridge whose owner is the test's thread.
struct Local {
    morph::exec::ThreadPoolExecutor pool{4};
    morph::exec::MainThreadExecutor exec;
    morph::backend::LocalBackend* backend = nullptr;
    std::optional<Bridge> bridge;

    Local() {
        auto local = std::make_unique<morph::backend::LocalBackend>(pool);
        backend = local.get();
        bridge.emplace(std::move(local), exec);
        proc_test::reset(&exec);
    }
    Local(const Local&) = delete;
    Local& operator=(const Local&) = delete;
    Local(Local&&) = delete;
    Local& operator=(Local&&) = delete;
    ~Local() {
        bridge.reset();
        proc_test::clear();
    }
};

/// A bridge to a `RemoteServer` in the same process.
struct Remote {
    morph::exec::ThreadPoolExecutor pool{4};
    morph::exec::MainThreadExecutor exec;
    std::shared_ptr<morph::backend::RemoteServer> server;
    std::optional<Bridge> bridge;

    explicit Remote(morph::backend::ServerConfig config = {},
                    std::shared_ptr<morph::session::IAuthorizer> authorizer = nullptr) {
        server = std::make_shared<morph::backend::RemoteServer>(pool, std::move(authorizer), std::move(config));
        bridge.emplace(std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec);
        proc_test::reset(&exec);
    }
    Remote(const Remote&) = delete;
    Remote& operator=(const Remote&) = delete;
    Remote(Remote&&) = delete;
    Remote& operator=(Remote&&) = delete;
    ~Remote() {
        bridge.reset();
        proc_test::clear();
    }
};

/// Has a handler of account @p id hold its gate until `releaseHold` is settled.
void holdAccount(morph::exec::MainThreadExecutor& exec, BridgeHandler<proc_test::PtAccount, AllowShared>& handler,
                 std::int64_t id) {
    handler.execute(proc_test::PtHold{.id = id}).then([](std::int64_t) {}).onError([](const std::exception_ptr&) {});
    REQUIRE(pumpUntil(exec, [] { return probe().holding.load(); }));
}

}  // namespace

TEST_CASE("within one acquire, gates are taken in ascending key order, whatever order the procedure names them",
          "[procedure]") {
    Local env;
    BridgeHandler<proc_test::PtAccount, AllowShared> holder{*env.bridge, &env.exec};
    BridgeHandler<proc_test::PtAccount, AllowShared> other{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 1, .amount = 0})) == 0);
    REQUIRE(valueOf(env.exec, other.execute(proc_test::PtDeposit{.id = 2, .amount = 10})) == 10);
    holdAccount(env.exec, holder, 1);

    // Names 2 before 1. Waiting for 1, it holds nothing, so an action on 2 still runs.
    auto const moved = watch(procedures.execute(proc_test::PtTransfer{.from = 2, .to = 1, .amount = 3}));
    REQUIRE(pumpUntil(env.exec, [] { return probe().attempts.load() == 1; }));
    pumpFor(env.exec, 100ms);
    REQUIRE(valueOf(env.exec, other.execute(proc_test::PtDeposit{.id = 2, .amount = 1})) == 11);
    REQUIRE_FALSE(moved->done());

    probe().releaseHold->resolve(0);
    REQUIRE(pumpUntil(env.exec, [&] { return moved->done(); }));
    REQUIRE(moved->error == nullptr);
    REQUIRE(moved->value->from == 8);
    REQUIRE(moved->value->to == 3);
    REQUIRE(probe().attempts.load() == 1);
}

namespace {

void opposite(morph::exec::MainThreadExecutor& exec, Bridge& bridge) {
    BridgeHandler<Procedures> east{bridge, &exec};
    BridgeHandler<Procedures> west{bridge, &exec};
    BridgeHandler<proc_test::PtAccount, AllowShared> first{bridge, &exec};
    BridgeHandler<proc_test::PtAccount, AllowShared> second{bridge, &exec};
    REQUIRE(valueOf(exec, first.execute(proc_test::PtDeposit{.id = 11, .amount = 100})) == 100);
    REQUIRE(valueOf(exec, second.execute(proc_test::PtDeposit{.id = 12, .amount = 100})) == 100);
    probe().attempts = 0;
    std::vector<std::shared_ptr<Outcome<proc_test::PtBalances>>> outcomes;
    for (int round = 0; round < 20; ++round) {
        outcomes.push_back(watch(east.execute(proc_test::PtTransfer{.from = 11, .to = 12, .amount = 1})));
        outcomes.push_back(watch(west.execute(proc_test::PtTransfer{.from = 12, .to = 11, .amount = 2})));
    }
    REQUIRE(pumpUntil(
        exec, [&] { return std::ranges::all_of(outcomes, [](auto const& outcome) { return outcome->done(); }); }));
    for (auto const& outcome : outcomes) {
        REQUIRE(outcome->error == nullptr);
    }
    // One attempt each: in ascending order every gate is one waited for, so nothing conflicted and the retry,
    // which would also finish them, never ran.
    REQUIRE(probe().attempts.load() == static_cast<int>(outcomes.size()));
    REQUIRE(valueOf(exec, first.execute(proc_test::PtDeposit{.id = 11, .amount = 0})) == 120);
    REQUIRE(valueOf(exec, second.execute(proc_test::PtDeposit{.id = 12, .amount = 0})) == 80);
}

}  // namespace

TEST_CASE("two procedures naming the same instances in opposite orders both finish, on LocalBackend", "[procedure]") {
    Local env;
    opposite(env.exec, *env.bridge);
}

TEST_CASE("two procedures naming the same instances in opposite orders both finish, behind RemoteServer",
          "[procedure][remote]") {
    Remote env;
    opposite(env.exec, *env.bridge);
}

TEST_CASE("no other action observes an instance between a procedure's two calls", "[procedure]") {
    Local env;
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 21, .amount = 0})) == 0);

    auto const run = watch(procedures.execute(proc_test::PtBetween{.id = 21}));
    REQUIRE(pumpUntil(env.exec, [] { return probe().paused.load(); }));
    auto const queued = watch(client.execute(proc_test::PtDeposit{.id = 21, .amount = 100}));
    pumpFor(env.exec, 50ms);
    REQUIRE_FALSE(queued->done());

    probe().releasePause->resolve(0);
    REQUIRE(pumpUntil(env.exec, [&] { return run->done() && queued->done(); }));
    REQUIRE(*run->value == 12);
    REQUIRE(*queued->value == 112);
}

TEST_CASE("a later acquire below a held gate takes it only if it is free, and otherwise conflicts without waiting",
          "[procedure]") {
    Local env;
    BridgeHandler<proc_test::PtAccount, AllowShared> holder{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};

    // Free: the try succeeds.
    REQUIRE(valueOf(env.exec, procedures.execute(proc_test::PtOrdered{.first = 32, .second = 31})) == 1);
    REQUIRE(probe().attempts.load() == 1);

    // Held: every attempt conflicts at once, and the third conflict reaches the caller.
    probe().attempts = 0;
    // The procedure's instances went with its last reference: this one is new.
    REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 31, .amount = 0})) == 0);
    holdAccount(env.exec, holder, 31);
    auto const conflicted = watch(procedures.execute(proc_test::PtOrdered{.first = 32, .second = 31}));
    REQUIRE(pumpUntil(env.exec, [&] { return conflicted->done(); }));
    REQUIRE(holds<morph::procedure::ProcedureConflictError>(conflicted->error));
    REQUIRE(probe().attempts.load() == morph::procedure::kConflictAttempts);

    // Nothing of the failed attempts is held: 32 takes an action at once.
    BridgeHandler<proc_test::PtAccount, AllowShared> second{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, second.execute(proc_test::PtDeposit{.id = 32, .amount = 0})) == 0);
    probe().releaseHold->resolve(0);
    REQUIRE(pumpUntil(env.exec, [] { return !probe().notes().empty() && probe().notes().back() == "hold-end"; }));
}

TEST_CASE("a conflict that clears runs the procedure again; one after the commit point is not retried",
          "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, procedures.execute(proc_test::PtFlaky{.conflicts = 2, .afterCommit = false})) == 3);
    REQUIRE(probe().attempts.load() == 3);

    probe().attempts = 0;
    auto const persistent = watch(procedures.execute(proc_test::PtFlaky{.conflicts = 5, .afterCommit = false}));
    REQUIRE(pumpUntil(env.exec, [&] { return persistent->done(); }));
    REQUIRE(holds<morph::procedure::ProcedureConflictError>(persistent->error));
    REQUIRE(probe().attempts.load() == 3);

    probe().attempts = 0;
    auto const committed = watch(procedures.execute(proc_test::PtFlaky{.conflicts = 0, .afterCommit = true}));
    REQUIRE(pumpUntil(env.exec, [&] { return committed->done(); }));
    REQUIRE(holds<morph::procedure::ProcedureApplyError>(committed->error));
    REQUIRE(probe().attempts.load() == 1);
}

TEST_CASE("acquire and a second commit after the commit point are refused", "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const flags = valueOf(env.exec, procedures.execute(proc_test::PtAfterCommit{.id = 41}));
    REQUIRE(flags.first);
    REQUIRE(flags.second);
}

TEST_CASE(
    "an attempt holds at most kMaxAcquired instances, one key named twice is one, and a refused acquire "
    "takes nothing",
    "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const flags = valueOf(env.exec, procedures.execute(proc_test::PtMany{.base = 500}));
    REQUIRE(flags.first);
    REQUIRE(flags.second);
    STATIC_REQUIRE(morph::procedure::kMaxAcquired == 16);
}

TEST_CASE("the acquire timeout ends a wait with ProcedureBusyError, and the abandoned wait takes nothing",
          "[procedure]") {
    Local env;
    env.backend->setProcedureOptions(morph::procedure::ProcedureOptions{.acquireTimeout = 50ms});
    BridgeHandler<proc_test::PtAccount, AllowShared> holder{*env.bridge, &env.exec};
    BridgeHandler<proc_test::PtAccount, AllowShared> other{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 61, .amount = 0})) == 0);
    REQUIRE(valueOf(env.exec, other.execute(proc_test::PtDeposit{.id = 62, .amount = 0})) == 0);
    holdAccount(env.exec, holder, 61);

    auto const busy = watch(procedures.execute(proc_test::PtTransfer{.from = 61, .to = 62, .amount = 1}));
    REQUIRE(pumpUntil(env.exec, [&] { return busy->done(); }));
    REQUIRE(holds<morph::procedure::ProcedureBusyError>(busy->error));
    REQUIRE(probe().attempts.load() == 1);
    // 62 sorts above 61, so it was never taken.
    REQUIRE(valueOf(env.exec, other.execute(proc_test::PtDeposit{.id = 62, .amount = 1})) == 1);

    // Once the holder ends, the abandoned queue entry passes the gate on and the next action runs.
    probe().releaseHold->resolve(0);
    REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 61, .amount = 1})) == 1);
}

TEST_CASE("the acquire timeout accepts above zero up to 60 s and refuses the rest", "[procedure]") {
    using morph::procedure::ProcedureOptions;
    REQUIRE_THROWS_AS(ProcedureOptions{.acquireTimeout = 0ms}.validate(), std::invalid_argument);
    REQUIRE_THROWS_AS(ProcedureOptions{.acquireTimeout = -1ms}.validate(), std::invalid_argument);
    REQUIRE_THROWS_AS(ProcedureOptions{.acquireTimeout = 60001ms}.validate(), std::invalid_argument);
    REQUIRE_NOTHROW(ProcedureOptions{.acquireTimeout = 1ms}.validate());
    REQUIRE_NOTHROW(ProcedureOptions{.acquireTimeout = 60s}.validate());
    REQUIRE(ProcedureOptions{}.acquireTimeout == 5s);

    morph::exec::ThreadPoolExecutor pool{1};
    morph::backend::LocalBackend backend{pool};
    REQUIRE_THROWS_AS(backend.setProcedureOptions(ProcedureOptions{.acquireTimeout = 0ms}), std::invalid_argument);
    morph::backend::ServerConfig config;
    config.procedures.acquireTimeout = 0ms;
    REQUIRE_THROWS_AS(std::make_shared<morph::backend::RemoteServer>(pool, nullptr, config), std::invalid_argument);
}

TEST_CASE("a stateless model gets a temporary instance per name, with no gate", "[procedure]") {
    Local env;
    BridgeHandler<Procedures> first{*env.bridge, &env.exec};
    BridgeHandler<Procedures> second{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, first.execute(proc_test::PtTemps{})) == 1);

    auto const one = watch(first.execute(proc_test::PtTogether{}));
    auto const two = watch(second.execute(proc_test::PtTogether{}));
    REQUIRE(pumpUntil(env.exec, [&] { return one->done() && two->done(); }));
    REQUIRE(*one->value == 1);
    REQUIRE(*two->value == 1);
}

TEST_CASE("a throw before the commit point, in commit, and after it: what the caller, the journal and the hook see",
          "[procedure][journal]") {
    Local env;
    auto log = std::make_shared<morph::journal::InMemoryActionLog>(env.exec);
    morph::journal::ScopedActionLog const scoped{log};
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 71, .amount = 0})) == 0);

    auto const procedureEntries = [&] {
        std::vector<morph::journal::LogEntry> found;
        for (auto const& entry : log->entries()) {
            if (entry.modelType == "morph.Procedures") {
                found.push_back(entry);
            }
        }
        return found;
    };

    SECTION("Preparing: the plain exception, no commit state, no hook") {
        auto const failed = watch(procedures.execute(proc_test::PtFail{.id = 71, .where = 0}));
        REQUIRE(pumpUntil(env.exec, [&] { return failed->done() && procedureEntries().size() == 1; }));
        REQUIRE(holds<std::runtime_error>(failed->error));
        REQUIRE_FALSE(holds<morph::procedure::ProcedureApplyError>(failed->error));
        auto const entry = procedureEntries().front();
        REQUIRE(entry.outcome == morph::journal::Outcome::Failed);
        REQUIRE(entry.commit.empty());
        REQUIRE(entry.touched == std::vector<std::string>{"PT_Account/71"});
        REQUIRE(probe().hooks.empty());
    }

    SECTION("Committing: the exception, commit unknown, the hook told") {
        auto const failed = watch(procedures.execute(proc_test::PtFail{.id = 71, .where = 1}));
        REQUIRE(pumpUntil(env.exec, [&] { return failed->done() && procedureEntries().size() == 1; }));
        REQUIRE(holds<std::runtime_error>(failed->error));
        REQUIRE_FALSE(holds<morph::procedure::ProcedureApplyError>(failed->error));
        auto const entry = procedureEntries().front();
        REQUIRE(entry.outcome == morph::journal::Outcome::Failed);
        REQUIRE(entry.commit == "unknown");
        REQUIRE(entry.error == "commit broke");
        REQUIRE(probe().hooks == std::vector<Phase>{Phase::Committing});
    }

    SECTION("Committed: ProcedureApplyError, journaled Succeeded, the hook runs inside the lease") {
        {
            std::scoped_lock const lock{probe().mtx};
            probe().order.clear();
        }
        auto const failed = watch(procedures.execute(proc_test::PtFail{.id = 71, .where = 2}));
        REQUIRE(pumpUntil(env.exec, [] { return probe().paused.load(); }));
        auto const queued = watch(client.execute(proc_test::PtDeposit{.id = 71, .amount = 100}));
        pumpFor(env.exec, 30ms);
        probe().releasePause->resolve(0);
        REQUIRE(
            pumpUntil(env.exec, [&] { return failed->done() && queued->done() && procedureEntries().size() == 1; }));
        REQUIRE(holds<morph::procedure::ProcedureApplyError>(failed->error));
        try {
            std::rethrow_exception(failed->error);
        } catch (const morph::procedure::ProcedureApplyError& error) {
            REQUIRE(error.cause() == "apply broke");
            REQUIRE(std::string{error.what()} == "procedure committed but did not finish: apply broke");
        }
        auto const entry = procedureEntries().front();
        REQUIRE(entry.outcome == morph::journal::Outcome::Succeeded);
        REQUIRE(entry.commit == "committed");
        REQUIRE(entry.error == "apply broke");
        REQUIRE(entry.result.empty());
        REQUIRE(probe().hooks == std::vector<Phase>{Phase::Committed});
        auto const notes = probe().notes();
        auto const hook = std::ranges::find(notes, "hook");
        auto const deposit = std::ranges::find(notes, std::string{"deposit 71"});
        REQUIRE(hook != notes.end());
        REQUIRE(deposit != notes.end());
        REQUIRE(hook < deposit);
        REQUIRE(*queued->value == 105);
    }
}

TEST_CASE("a procedure is one journal entry, naming what it acquired in the order it named them",
          "[procedure][journal]") {
    Local env;
    auto log = std::make_shared<morph::journal::InMemoryActionLog>(env.exec);
    morph::journal::ScopedActionLog const scoped{log};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, procedures.execute(proc_test::PtTransfer{.from = 82, .to = 81, .amount = 4})).to == 4);
    REQUIRE(pumpUntil(env.exec, [&] { return !log->entries().empty(); }));
    pumpFor(env.exec, 20ms);
    auto const entries = log->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries.front().modelType == "morph.Procedures");
    REQUIRE(entries.front().actionType == "PT_Transfer");
    REQUIRE(entries.front().outcome == morph::journal::Outcome::Succeeded);
    REQUIRE(entries.front().touched == std::vector<std::string>{"PT_Account/82", "PT_Account/81"});
    REQUIRE(entries.front().commit.empty());
}

TEST_CASE("a procedure's guard is the only check: a refusal runs nothing", "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const refused = watch(procedures.execute(proc_test::PtGuarded{}));
    REQUIRE(pumpUntil(env.exec, [&] { return refused->done(); }));
    REQUIRE(refused->error != nullptr);
    REQUIRE(probe().bodies.load() == 0);
}

TEST_CASE("one handler's procedures run one after another", "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const first = watch(procedures.execute(proc_test::PtSlow{.tag = 1}));
    auto const second = watch(procedures.execute(proc_test::PtSlow{.tag = 2}));
    REQUIRE(pumpUntil(env.exec, [] { return !probe().notes().empty(); }));
    pumpFor(env.exec, 30ms);
    REQUIRE(probe().notes() == std::vector<std::string>{"start 1"});
    probe().releasePause->resolve(0);
    REQUIRE(pumpUntil(env.exec, [&] { return first->done() && second->done(); }));
    REQUIRE(probe().notes() == std::vector<std::string>{"start 1", "end 1", "start 2", "end 2"});
}

TEST_CASE("a handle used after its procedure ended throws, and so does a second call while one is in flight",
          "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, procedures.execute(proc_test::PtKeep{.id = 91})) == 1);
    REQUIRE(probe().kept.has_value());
    REQUIRE_THROWS_AS(static_cast<void>(probe().kept->call([](proc_test::PtAccount& /*model*/) { return 0; })),
                      std::logic_error);
    probe().kept.reset();

    REQUIRE(valueOf(env.exec, procedures.execute(proc_test::PtOverlap{.id = 92})) == 1);
}

TEST_CASE("procedures run behind RemoteServer: a transfer and its refusals", "[procedure][remote]") {
    Remote env;
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 101, .amount = 10})) == 10);
    auto const moved =
        valueOf(env.exec, procedures.execute(proc_test::PtTransfer{.from = 101, .to = 102, .amount = 4}));
    REQUIRE(moved.from == 6);
    REQUIRE(moved.to == 4);
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 101, .amount = 0})) == 6);
    auto const flags = valueOf(env.exec, procedures.execute(proc_test::PtMany{.base = 700}));
    REQUIRE(flags.first);
    REQUIRE(flags.second);
    REQUIRE(valueOf(env.exec, procedures.execute(proc_test::PtAfterCommit{.id = 141})).first);
}

TEST_CASE("journal::replay refuses procedure entries", "[procedure][journal]") {
    REQUIRE_THROWS_AS(morph::journal::replay("morph.Procedures", {}), std::runtime_error);
    morph::journal::LogEntry entry;
    entry.modelType = "morph.Procedures";
    entry.actionType = "PT_Transfer";
    entry.payload = R"({"from":1,"to":2,"amount":3})";
    try {
        static_cast<void>(morph::journal::replay("PT_Account", {entry}));
        FAIL("replay accepted a procedure entry");
    } catch (const std::runtime_error& error) {
        REQUIRE(std::string_view{error.what()}.contains("not replayable"));
    }
}

TEST_CASE("a journal entry's touched and commit fields round-trip, and a line without them reads as empty",
          "[procedure][journal]") {
    morph::journal::LogEntry entry;
    entry.modelType = "morph.Procedures";
    entry.actionType = "PT_Transfer";
    entry.touched = {"PT_Account/1", "PT_Calc"};
    entry.commit = "unknown";
    auto const back = morph::journal::fromJson(morph::journal::toJson(entry));
    REQUIRE(back.touched == entry.touched);
    REQUIRE(back.commit == "unknown");

    auto const old = morph::journal::fromJson(R"({"seq":1,"modelType":"PT_Account","actionType":"PT_Deposit"})");
    REQUIRE(old.touched.empty());
    REQUIRE(old.commit.empty());
}

namespace {

/// A `LocalBackend` that records whether, and where, it was told its owner.
struct OwnerSeen final : morph::backend::LocalBackend {
    using LocalBackend::LocalBackend;
    std::atomic<bool> told{false};
    std::atomic<bool> toldOnOwner{false};

    void setOwner(const morph::exec::detail::OwnerAffinity& owner) override {
        toldOnOwner = owner.here();
        told = true;
        LocalBackend::setOwner(owner);
    }
};

}  // namespace

TEST_CASE("SynchronousBackendAdapter names its control strand to the wrapped backend as its owner",
          "[procedure][backend]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::ThreadPoolExecutor control{1};
    morph::exec::MainThreadExecutor exec;
    auto inner = std::make_shared<OwnerSeen>(pool);
    proc_test::reset(&exec);
    {
        Bridge bridge{std::make_unique<morph::backend::SynchronousBackendAdapter>(inner, control), exec};
        REQUIRE(pumpUntil(exec, [&] { return inner->told.load(); }));
        REQUIRE(inner->toldOnOwner.load());

        // A procedure's keyed acquire posts to the wrapped backend's owner, which is the strand.
        BridgeHandler<Procedures> procedures{bridge, &exec};
        auto const moved =
            valueOf(exec, procedures.execute(proc_test::PtTransfer{.from = 901, .to = 902, .amount = 2}));
        REQUIRE(moved.from == -2);
        REQUIRE(moved.to == 2);
    }
    proc_test::clear();
}

// ── Effects: what a procedure declares, and what its server announces ────────

TEST_CASE("changesInstanceOf is a procedure's alone, on a keyed model that keeps state", "[procedure][effects]") {
    using morph::effects::Kind;
    using morph::effects::detail::DeclaredEffect;
    using morph::effects::detail::EffectOf;
    using morph::effects::detail::EffectsMap;
    using morph::model::detail::ActionResult;
    using morph::model::detail::ActionResultSlotMap;

    auto const watchable = EffectOf<morph::effects::changesInstanceOf<proc_test::PtAccount>>::value();
    REQUIRE(watchable.kind == Kind::ChangesInstanceOf);
    REQUIRE(watchable.model == "PT_Account");
    REQUIRE(watchable.watchable);
    REQUIRE_FALSE(EffectOf<morph::effects::changesInstanceOf<proc_test::PtCalc>>::value().watchable);

    ActionResultSlotMap slots;
    for (std::string const id : {"P_Move", "A_Plain"}) {
        slots.emplace(id, ActionResult{.action = typeid(int), .resultSlots = {}, .holders = {}});
    }
    std::vector<std::string> const procedures{"P_Move"};
    auto const refusal = [&](std::string const& actionId, DeclaredEffect const& effect) -> std::string {
        EffectsMap declared;
        morph::effects::detail::addEffects(declared, actionId, {effect});
        try {
            static_cast<void>(
                morph::effects::detail::resolveForTesting({}, slots, declared, {}, {}, {}, {}, procedures));
        } catch (const morph::model::EffectsRegistrationError& error) {
            return error.what();
        }
        return {};
    };

    SECTION("accepted on a procedure, and listed as changing the model") {
        EffectsMap declared;
        morph::effects::detail::addEffects(declared, "P_Move", {watchable});
        auto const resolved =
            morph::effects::detail::resolveForTesting({}, slots, declared, {}, {}, {}, {}, procedures);
        REQUIRE(resolved.effectsOf("P_Move") ==
                std::vector<morph::effects::Effect>{{.kind = Kind::ChangesInstanceOf, .record = "PT_Account"}});
        REQUIRE(resolved.proceduresChanging("PT_Account") == std::vector<std::string>{"P_Move"});
        REQUIRE(resolved.proceduresChanging("PT_Calc").empty());
    }
    SECTION("refused on an ordinary action") {
        REQUIRE(refusal("A_Plain", watchable).contains("only a procedure may declare"));
    }
    SECTION("refused for a model no client can watch") {
        auto const stateless = EffectOf<morph::effects::changesInstanceOf<proc_test::PtCalc>>::value();
        REQUIRE(refusal("P_Move", stateless).contains("not a keyed model that keeps state"));
    }
    SECTION("changesInstance refused on a procedure, still accepted on an ordinary action") {
        DeclaredEffect const instance{
            .kind = Kind::ChangesInstance, .record = std::nullopt, .model = {}, .watchable = false};
        REQUIRE(refusal("P_Move", instance).contains("is a procedure and declares changesInstance"));
        REQUIRE(refusal("A_Plain", instance).empty());
    }
    SECTION("the process registry holds the declarations above") {
        REQUIRE(morph::effects::effectsOf("PT_Transfer") ==
                std::vector<morph::effects::Effect>{{.kind = Kind::ChangesInstanceOf, .record = "PT_Account"}});
    }
}

TEST_CASE("journal::replay and SessionLog::undoLast refuse a model a procedure changes, and procedure entries",
          "[procedure][journal]") {
    try {
        static_cast<void>(morph::journal::replay("PT_Account", {}));
        FAIL("replay rebuilt a model a procedure changes");
    } catch (const std::runtime_error& error) {
        // The first of the procedures that declare it, by id: PT_Fail and PT_Transfer both do.
        REQUIRE(std::string_view{error.what()}.contains("is changed by the procedure PT_Fail"));
    }

    morph::exec::MainThreadExecutor exec;
    morph::journal::SessionLog log{exec};
    morph::journal::LogEntry entry;
    entry.modelType = "morph.Procedures";
    entry.actionType = "PT_Transfer";
    entry.payload = R"({"from":1,"to":2,"amount":3})";
    entry.outcome = morph::journal::Outcome::Succeeded;
    log.append(entry);
    REQUIRE_THROWS_AS(log.undoLast("morph.Procedures"), std::runtime_error);
    REQUIRE(log.entries().size() == 1);
}

namespace {

constexpr std::string_view kProcHello = "pt-hello";

/// Negotiates events for the connection it arrives on.
class ProcHello final : public morph::backend::IEnvelopeService {
public:
    using IEnvelopeService::handle;

    [[nodiscard]] bool serves(std::string_view kind) const override { return kind == kProcHello; }

    [[nodiscard]] std::string handle(morph::wire::Envelope const& request,
                                     morph::session::IAuthorizer const& /*authorizer*/) override {
        return morph::wire::encode(morph::wire::makeOk(request.callId));
    }

    [[nodiscard]] std::string handle(morph::wire::Envelope const& request,
                                     morph::session::IAuthorizer const& authorizer,
                                     morph::backend::ConnectionFacts& facts) override {
        facts.events = true;
        return handle(request, authorizer);
    }
};

/// A `RemoteServer` driven by envelopes, each connection's events kept.
struct EventRig {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor exec;
    std::shared_ptr<morph::backend::RemoteServer> server;
    struct Wire {
        std::mutex mtx;
        std::vector<std::string> sent;
    };
    std::map<morph::backend::ConnectionId, std::unique_ptr<Wire>> wires;

    EventRig() {
        morph::backend::ServerConfig config;
        // No coalescing window, so each change event is written before its fan-out task ends.
        config.coalesceWindow = std::chrono::milliseconds{0};
        config.services.push_back(std::make_shared<ProcHello>());
        server = std::make_shared<morph::backend::RemoteServer>(pool, nullptr, std::move(config));
        proc_test::reset(&exec);
    }
    EventRig(const EventRig&) = delete;
    EventRig& operator=(const EventRig&) = delete;
    EventRig(EventRig&&) = delete;
    EventRig& operator=(EventRig&&) = delete;
    ~EventRig() { proc_test::clear(); }

    morph::backend::ConnectionId connect() {
        auto const cid = server->openConnection();
        auto& wire = wires[cid];
        wire = std::make_unique<Wire>();
        server->setConnectionWriter(cid,
                                    morph::backend::ConnectionWriter{.write =
                                                                         [raw = wire.get()](std::string frame) {
                                                                             std::scoped_lock const lock{raw->mtx};
                                                                             raw->sent.push_back(std::move(frame));
                                                                         },
                                                                     .backlog = [] { return std::size_t{0}; }});
        morph::wire::Envelope hello;
        hello.kind = std::string{kProcHello};
        hello.callId = 1;
        REQUIRE(morph::wire::decode(server->handleInline(morph::wire::encode(hello), cid)).kind == "ok");
        return cid;
    }

    void watch(morph::backend::ConnectionId cid, std::vector<std::string> const& primaries) const {
        morph::wire::WatchBody body;
        for (auto const& primary : primaries) {
            body.instances.push_back({.modelType = "PT_Account", .primary = primary});
        }
        morph::wire::Envelope env;
        env.kind = std::string{morph::wire::kWatchKind};
        env.callId = 2;
        env.body = glz::write_json(body).value_or(std::string{});
        REQUIRE(morph::wire::decode(server->handleInline(morph::wire::encode(env), cid)).kind == "ok");
    }

    [[nodiscard]] std::uint64_t procedures(morph::backend::ConnectionId cid) const {
        auto const reply = morph::wire::decode(
            server->handleInline(morph::wire::encode(morph::wire::makeRegister("morph.Procedures")), cid));
        REQUIRE(reply.kind == "ok");
        return reply.modelId;
    }

    morph::wire::Envelope execute(morph::backend::ConnectionId cid, std::uint64_t mid, std::string_view action,
                                  std::string body) {
        morph::wire::Envelope env;
        env.kind = "execute";
        env.callId = 9;
        env.modelId = mid;
        env.modelType = "morph.Procedures";
        env.actionType = std::string{action};
        env.body = std::move(body);
        auto waiter = std::make_shared<morph::testing::WaitReply>();
        server->handle(morph::wire::encode(env), [waiter](std::string const& msg) { (*waiter)(msg); }, cid);
        REQUIRE(waiter->await());
        flush();
        return waiter->env;
    }

    void flush() const {
        std::latch done{1};
        server->strand().post([&done] { done.count_down(); });
        done.wait();
    }

    /// The primaries of the instances each `changes` event @p cid received named, one list per event.
    std::vector<std::vector<std::string>> told(morph::backend::ConnectionId cid) {
        std::vector<std::string> frames;
        {
            std::scoped_lock const lock{wires.at(cid)->mtx};
            frames = wires.at(cid)->sent;
        }
        std::vector<std::vector<std::string>> events;
        for (auto const& frame : frames) {
            auto const env = morph::wire::decode(frame);
            morph::wire::EventBody event;
            REQUIRE_FALSE(glz::read_json(event, env.body));
            if (event.topic != morph::wire::kChangesTopic) {
                continue;
            }
            auto const body = morph::wire::readChangesBody(event.payload.str);
            REQUIRE(body);
            std::vector<std::string> primaries;
            for (auto const& topic : body->instances) {
                REQUIRE(topic.modelType == "PT_Account");
                primaries.push_back(topic.primary);
            }
            events.push_back(std::move(primaries));
        }
        return events;
    }
};

}  // namespace

TEST_CASE("a procedure's acquired instances reach their watchers after success and after the commit point began",
          "[procedure][remote][effects]") {
    EventRig rig;
    auto const caller = rig.connect();
    auto const watcher = rig.connect();
    auto const bystander = rig.connect();
    rig.watch(watcher, {"201", "202"});
    rig.watch(bystander, {"203"});
    auto const host = rig.procedures(caller);

    REQUIRE(rig.execute(caller, host, "PT_Transfer", R"({"from":202,"to":201,"amount":1})").kind == "ok");
    REQUIRE(rig.told(watcher) == std::vector<std::vector<std::string>>{{"202", "201"}});

    // Failed before the commit point: nothing was written, so nothing is announced.
    REQUIRE(rig.execute(caller, host, "PT_Fail", R"({"id":201,"where":0})").kind == "err");
    REQUIRE(rig.told(watcher).size() == 1);

    // Failed in commit: the store may hold the writes, so the watchers are told.
    REQUIRE(rig.execute(caller, host, "PT_Fail", R"({"id":201,"where":1})").kind == "err");
    REQUIRE(rig.told(watcher) == std::vector<std::vector<std::string>>{{"202", "201"}, {"201"}});
    REQUIRE(rig.told(bystander).empty());
    REQUIRE(rig.told(caller).empty());
}

namespace {

/// A log that keeps a failure and refuses a success.
class SuccessRefusingLog final : public morph::journal::IActionLog {
public:
    void append(morph::journal::LogEntry entry) override {
        if (entry.outcome == morph::journal::Outcome::Succeeded) {
            throw std::runtime_error{"the log is full"};
        }
    }
    void flush() override {}
    [[nodiscard]] std::vector<morph::journal::LogEntry> entries(std::string_view /*entityKey*/ = {}) const override {
        return {};
    }
};

}  // namespace

// Mutations: in `LocalBackend::finishLocal`, announce nothing; in `announceProcedure`, return when the procedure
// failed (the second and third events are missing).
TEST_CASE("a local backend posts the instances a procedure acquired to its event handler", "[procedure][effects]") {
    Local env;
    std::vector<std::vector<std::string>> told;
    env.backend->setEventHandler(
        [&told](morph::wire::EventBody const& event) {
            REQUIRE(event.topic == morph::wire::kChangesTopic);
            auto const body = morph::wire::readChangesBody(event.payload.str);
            REQUIRE(body);
            REQUIRE(body->records.empty());
            std::vector<std::string> primaries;
            for (auto const& topic : body->instances) {
                REQUIRE(topic.modelType == "PT_Account");
                primaries.push_back(topic.primary);
            }
            told.push_back(std::move(primaries));
        },
        &env.exec);
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const run = [&env](auto completion) {
        auto const outcome = watch(std::move(completion));
        REQUIRE(pumpUntil(env.exec, [&] { return outcome->done(); }));
        return outcome->error == nullptr;
    };

    REQUIRE(run(procedures.execute(proc_test::PtTransfer{.from = 212, .to = 211, .amount = 1})));
    REQUIRE(told == std::vector<std::vector<std::string>>{{"212", "211"}});

    // Failed before the commit point, and one that declares no effects: nothing to tell.
    REQUIRE_FALSE(run(procedures.execute(proc_test::PtFail{.id = 211, .where = 0})));
    REQUIRE(run(procedures.execute(proc_test::PtOrdered{.first = 211, .second = 212})));
    REQUIRE(told.size() == 1);

    REQUIRE_FALSE(run(procedures.execute(proc_test::PtFail{.id = 211, .where = 1})));
    REQUIRE(told.size() == 2);
    REQUIRE(told.back() == std::vector<std::string>{"211"});

    // It ran and committed; only its journal entry was refused.
    {
        morph::journal::ScopedActionLog const scoped{std::make_shared<SuccessRefusingLog>()};
        BridgeHandler<Procedures> logged{*env.bridge, &env.exec};
        REQUIRE_FALSE(run(logged.execute(proc_test::PtTransfer{.from = 211, .to = 213, .amount = 1})));
    }
    REQUIRE(told.size() == 3);
    REQUIRE(told.back() == std::vector<std::string>{"211", "213"});

    env.backend->setEventHandler(nullptr, nullptr);
    REQUIRE(run(procedures.execute(proc_test::PtTransfer{.from = 212, .to = 211, .amount = 1})));
    REQUIRE(told.size() == 3);
}

// ── Admission and authorisation ──────────────────────────────────────────────

TEST_CASE("maxLiveModels refuses a new shared instance before constructing it, on both paths that create one",
          "[procedure][remote]") {
    morph::backend::ServerConfig config;
    config.limits.maxLiveModels = 2;
    Remote env{std::move(config)};
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 301, .amount = 1})) == 1);
    REQUIRE(probe().constructed.load() == 1);

    SECTION("a procedure's acquire") {
        // The procedures' host is the second live model; 302 would be a third.
        BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
        auto const refused = watch(procedures.execute(proc_test::PtTransfer{.from = 301, .to = 302, .amount = 1}));
        REQUIRE(pumpUntil(env.exec, [&] { return refused->done(); }));
        REQUIRE(refused->error != nullptr);
        REQUIRE(probe().constructed.load() == 1);
        REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 301, .amount = 0})) == 1);
    }
    SECTION("a client's shared attach") {
        BridgeHandler<proc_test::PtAccount, AllowShared> second{*env.bridge, &env.exec};
        REQUIRE(valueOf(env.exec, second.execute(proc_test::PtDeposit{.id = 303, .amount = 1})) == 1);
        BridgeHandler<proc_test::PtAccount, AllowShared> third{*env.bridge, &env.exec};
        auto const refused = watch(third.execute(proc_test::PtDeposit{.id = 304, .amount = 1}));
        REQUIRE(pumpUntil(env.exec, [&] { return refused->done(); }));
        REQUIRE(refused->error != nullptr);
        REQUIRE(probe().constructed.load() == 2);
    }
}

namespace {

/// Allows every action, and every instance but the procedures' host's, counting the instance checks.
struct OnlyTheHost final : morph::session::IAuthorizer {
    mutable std::atomic<int> hostChecks{0};
    mutable std::atomic<int> otherChecks{0};

    [[nodiscard]] bool authorize(const morph::session::Context& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }
    [[nodiscard]] bool authorizeInstance(const morph::session::Context& /*ctx*/, std::string_view modelType,
                                         std::string_view /*actionType*/, std::uint64_t /*modelId*/,
                                         std::string_view /*ownerPrincipal*/) const override {
        if (modelType == "morph.Procedures") {
            hostChecks.fetch_add(1);
            return true;
        }
        otherChecks.fetch_add(1);
        return false;
    }
};

}  // namespace

TEST_CASE("acquire consults no authorizer: one that refuses every instance but the host lets a procedure run",
          "[procedure][remote]") {
    auto const authorizer = std::make_shared<OnlyTheHost>();
    Remote env{{}, authorizer};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const moved =
        valueOf(env.exec, procedures.execute(proc_test::PtTransfer{.from = 311, .to = 312, .amount = 3}));
    REQUIRE(moved.from == -3);
    REQUIRE(moved.to == 3);
    REQUIRE(authorizer->hostChecks.load() >= 1);
    REQUIRE(authorizer->otherChecks.load() == 0);
}

TEST_CASE("a procedure's guard refuses behind RemoteServer too, and the body never runs", "[procedure][remote]") {
    Remote env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const refused = watch(procedures.execute(proc_test::PtGuarded{}));
    REQUIRE(pumpUntil(env.exec, [&] { return refused->done(); }));
    REQUIRE(refused->error != nullptr);
    REQUIRE(probe().bodies.load() == 0);
}

// ── Leases on every exit ─────────────────────────────────────────────────────

namespace {

morph::backend::ServerConfig withExecuteTimeout(std::chrono::milliseconds timeout) {
    morph::backend::ServerConfig config;
    config.limits.executeTimeout = timeout;
    return config;
}

}  // namespace

TEST_CASE("an executeTimeout while waiting for a gate gives back what the procedure held", "[procedure][remote]") {
    Remote env{withExecuteTimeout(150ms)};
    BridgeHandler<proc_test::PtAccount, AllowShared> holder{*env.bridge, &env.exec};
    BridgeHandler<proc_test::PtAccount, AllowShared> other{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 322, .amount = 0})) == 0);
    REQUIRE(valueOf(env.exec, other.execute(proc_test::PtDeposit{.id = 321, .amount = 0})) == 0);
    // A Task handler's hold would itself be stopped by the executeTimeout; a spin is not.
    holder.execute(proc_test::PtSpin{.id = 322}).then([](std::int64_t) {}).onError([](const std::exception_ptr&) {});
    REQUIRE(pumpUntil(env.exec, [] { return probe().holding.load(); }));

    // 321 sorts first and is taken; 322 is waited for until the deadline stops the procedure.
    auto const stopped = watch(procedures.execute(proc_test::PtTransfer{.from = 321, .to = 322, .amount = 1}));
    REQUIRE(pumpUntil(env.exec, [&] { return stopped->done(); }));
    REQUIRE(stopped->error != nullptr);
    REQUIRE(valueOf(env.exec, other.execute(proc_test::PtDeposit{.id = 321, .amount = 2})) == 2);
    probe().go = true;
    REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 322, .amount = 2})) == 2);
}

TEST_CASE("a stop between two calls ends the procedure at its next call and gives the instance back",
          "[procedure][remote]") {
    Remote env{withExecuteTimeout(100ms)};
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 331, .amount = 0})) == 0);

    auto const run = watch(procedures.execute(proc_test::PtBetween{.id = 331}));
    REQUIRE(pumpUntil(env.exec, [] { return probe().paused.load(); }));
    REQUIRE(pumpUntil(env.exec, [&] { return run->done(); }));
    REQUIRE(run->error != nullptr);
    auto const queued = watch(client.execute(proc_test::PtDeposit{.id = 331, .amount = 100}));
    probe().releasePause->resolve(0);
    // The call after the stop never ran: 5 from the first call, then the client's 100.
    REQUIRE(pumpUntil(env.exec, [&] { return queued->done(); }));
    REQUIRE(*queued->value == 105);
}

TEST_CASE("a stop after the commit point is deferred: the remaining calls run, then the instance is given back",
          "[procedure][remote]") {
    Remote env{withExecuteTimeout(100ms)};
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 341, .amount = 0})) == 0);

    auto const run = watch(procedures.execute(proc_test::PtCommitPause{.id = 341}));
    REQUIRE(pumpUntil(env.exec, [] { return probe().paused.load(); }));
    REQUIRE(pumpUntil(env.exec, [&] { return run->done(); }));
    REQUIRE(run->error != nullptr);
    auto const queued = watch(client.execute(proc_test::PtDeposit{.id = 341, .amount = 100}));
    probe().go = true;
    REQUIRE(pumpUntil(env.exec, [&] { return queued->done(); }));
    // 5 before the commit, 7 and 1 after it, then the client's 100.
    REQUIRE(*queued->value == 113);
}

// The name starts with a word: a leading `~` makes Catch2 run every case but this one when it is asked for by name.
TEST_CASE("LocalBackend's ~Bridge and RemoteServer teardown leave no account a suspended procedure acquired",
          "[procedure]") {
    SECTION("LocalBackend") {
        Local env;
        {
            BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
            static_cast<void>(watch(procedures.execute(proc_test::PtBetween{.id = 351})));
            REQUIRE(pumpUntil(env.exec, [] { return probe().paused.load(); }));
        }
        env.bridge.reset();
        probe().releasePause->resolve(0);
        pumpFor(env.exec, 50ms);
        REQUIRE(probe().constructed.load() == 1);
        REQUIRE(pumpUntil(env.exec, [] { return probe().destroyed.load() == probe().constructed.load(); }));
    }
    SECTION("RemoteServer") {
        Remote env;
        {
            BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
            static_cast<void>(watch(procedures.execute(proc_test::PtBetween{.id = 352})));
            REQUIRE(pumpUntil(env.exec, [] { return probe().paused.load(); }));
        }
        env.bridge.reset();
        env.server.reset();
        probe().releasePause->resolve(0);
        pumpFor(env.exec, 50ms);
        REQUIRE(probe().constructed.load() == 1);
        REQUIRE(pumpUntil(env.exec, [] { return probe().destroyed.load() == probe().constructed.load(); }));
    }
}

// ── Instances a procedure creates ────────────────────────────────────────────

TEST_CASE(
    "an instance a procedure creates is shared while it holds it, and one its failed acquire made is not "
    "handed on",
    "[procedure]") {
    SECTION("shared: a client attaching while the procedure holds it gets the same instance") {
        Local env;
        BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
        BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
        auto const run = watch(procedures.execute(proc_test::PtBetween{.id = 361}));
        REQUIRE(pumpUntil(env.exec, [] { return probe().paused.load(); }));
        auto const attached = watch(client.execute(proc_test::PtDeposit{.id = 361, .amount = 100}));
        pumpFor(env.exec, 30ms);
        REQUIRE_FALSE(attached->done());
        probe().releasePause->resolve(0);
        REQUIRE(pumpUntil(env.exec, [&] { return run->done() && attached->done(); }));
        REQUIRE(*run->value == 12);
        REQUIRE(*attached->value == 112);
        REQUIRE(probe().constructed.load() == 1);
    }
    SECTION("a failed acquire: the instance it created is settled failed, and the next attacher gets a fresh one") {
        Local env;
        env.backend->setProcedureOptions(morph::procedure::ProcedureOptions{.acquireTimeout = 300ms});
        BridgeHandler<proc_test::PtAccount, AllowShared> holder{*env.bridge, &env.exec};
        BridgeHandler<proc_test::PtAccount, AllowShared> early{*env.bridge, &env.exec};
        BridgeHandler<proc_test::PtAccount, AllowShared> later{*env.bridge, &env.exec};
        BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
        REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 372, .amount = 0})) == 0);
        holdAccount(env.exec, holder, 372);

        // 371 is created by the acquire and held while it waits for 372; a client attaches to it meanwhile.
        auto const busy = watch(procedures.execute(proc_test::PtTransfer{.from = 371, .to = 372, .amount = 1}));
        REQUIRE(pumpUntil(env.exec, [] { return probe().attempts.load() == 1; }));
        pumpFor(env.exec, 50ms);
        auto const attached = watch(early.execute(proc_test::PtDeposit{.id = 371, .amount = 7}));
        REQUIRE(pumpUntil(env.exec, [&] { return busy->done() && attached->done(); }));
        REQUIRE(holds<morph::procedure::ProcedureBusyError>(busy->error));

        // Its first action decided nothing: the acquire that made it failed, so it is not handed on.
        REQUIRE(valueOf(env.exec, later.execute(proc_test::PtDeposit{.id = 371, .amount = 1})) == 1);
        probe().releaseHold->resolve(0);
    }
}

// ── A context driven on its own ──────────────────────────────────────────────

namespace {

/// A backend's side that answers `attachShared` only when the test does.
struct LateHost final : morph::procedure::detail::IProcedureHost {
    void attachShared(std::string /*typeId*/, std::string /*primary*/, Factory /*factory*/, Attached done) override {
        attached = std::move(done);
    }
    void releaseShared(morph::exec::detail::ModelId mid) override { released.push_back(mid.v); }
    [[nodiscard]] std::shared_ptr<morph::exec::detail::ModelStrands> strands() const override { return strandsOfPool; }
    [[nodiscard]] std::shared_ptr<morph::async::detail::TimeoutScheduler> timeouts() override { return nullptr; }
    [[nodiscard]] std::chrono::milliseconds acquireTimeout() const override { return 1s; }

    Attached attached;
    std::shared_ptr<morph::exec::detail::ModelStrands> strandsOfPool;
    std::vector<std::uint64_t> released;
};

core::async::Task<int> awaitPending(std::shared_ptr<morph::procedure::detail::Pending<int>> pending) {
    co_return co_await morph::procedure::detail::PendingAwaiter<int>{std::move(pending)};
}

}  // namespace

TEST_CASE("a procedure run on no backend uses temporaries, retries a conflict, and acquires no keyed instance",
          "[procedure]") {
    morph::exec::MainThreadExecutor exec;
    proc_test::reset(&exec);
    Procedures host;
    CHECK(core::async::syncRun(host.execute(proc_test::PtTemps{})) == 1);
    CHECK(core::async::syncRun(host.execute(proc_test::PtFlaky{.conflicts = 1})) == 2);
    CHECK_THROWS_AS(core::async::syncRun(host.execute(proc_test::PtKeep{.id = 1})), std::logic_error);
    CHECK(probe().constructed.load() == 0);
    proc_test::clear();
}

TEST_CASE("only the entry of the procedure an instance last ran is decorated, and its report is taken once",
          "[procedure][journal]") {
    morph::exec::MainThreadExecutor exec;
    proc_test::reset(&exec);
    Procedures host;
    morph::journal::LogEntry entry;
    entry.actionType = "PT_Flaky";
    entry.outcome = morph::journal::Outcome::Failed;
    host.decorateLogEntry(entry);
    CHECK(entry.commit.empty());
    CHECK_FALSE(host.takeProcedureReport().has_value());

    CHECK_THROWS_AS(core::async::syncRun(host.execute(proc_test::PtFlaky{.conflicts = 0, .afterCommit = true})),
                    morph::procedure::ProcedureApplyError);
    morph::journal::LogEntry other;
    other.actionType = "PT_Deposit";
    other.outcome = morph::journal::Outcome::Failed;
    host.decorateLogEntry(other);
    CHECK(other.commit.empty());
    CHECK(other.outcome == morph::journal::Outcome::Failed);
    host.decorateLogEntry(entry);
    CHECK(entry.commit == "committed");
    CHECK(entry.outcome == morph::journal::Outcome::Succeeded);
    CHECK(entry.error == "a conflict after the commit");

    auto const report = host.takeProcedureReport();
    REQUIRE(report.has_value());
    CHECK(report->commit == "committed");
    CHECK_FALSE(host.takeProcedureReport().has_value());
    proc_test::clear();
}

TEST_CASE("one key names one instance of each model, a call that throws frees its handle, and commit calls nothing",
          "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const run = watch(procedures.execute(proc_test::PtMixed{.id = 401}));
    REQUIRE(pumpUntil(env.exec, [&] { return run->done(); }));
    CHECK(holds<morph::procedure::ProcedureApplyError>(run->error));
    // The hook runs on the account alone: the vault declares none, and the temporary holds no gate.
    CHECK(probe().notes() == std::vector<std::string>{"key 401 401", "balance 5", "the call broke",
                                                      "refused in commit", "origin none", "hook"});
    CHECK(probe().constructed.load() == 1);
}

TEST_CASE("a context refuses a stopped, an ended and a committing procedure", "[procedure]") {
    auto const make = [](core::async::StopToken token) {
        auto state = std::make_shared<morph::procedure::detail::State>();
        state->token = std::move(token);
        return state;
    };
    auto const acquire = [](morph::procedure::ProcedureContext& context) {
        auto [calc] = core::async::syncRun(context.acquire<proc_test::PtCalc>(morph::procedure::temporary));
        return calc;
    };
    auto const factor = [](proc_test::PtCalc& calc) { return calc.factor; };

    SECTION("a stop before the commit point ends the next acquire and the next call") {
        // NOLINTNEXTLINE(misc-const-correctness): request_stop is const only in libstdc++.
        core::async::StopSource stop;
        morph::procedure::ProcedureContext context{make(stop.get_token())};
        auto calc = acquire(context);
        CHECK(core::async::syncRun(calc.call(factor)) == 2);
        stop.request_stop();
        CHECK_THROWS_AS(calc.call(factor), core::async::OperationCancelled);
        CHECK_THROWS_AS(acquire(context), core::async::OperationCancelled);
        // After the commit point the calls run all the same.
        context.commit([] {});
        CHECK(core::async::syncRun(calc.call(factor)) == 2);
    }
    SECTION("an ended procedure acquires, calls and commits nothing") {
        auto const state = make({});
        morph::procedure::ProcedureContext context{state};
        auto calc = acquire(context);
        state->ended = true;
        CHECK_THROWS_AS(acquire(context), std::logic_error);
        CHECK_THROWS_AS(calc.call(factor), std::logic_error);
        bool committed = false;
        CHECK_THROWS_AS(context.commit([&] { committed = true; }), std::logic_error);
        CHECK_FALSE(committed);
    }
    SECTION("a commit that throws leaves the procedure committing, and it calls nothing") {
        morph::procedure::ProcedureContext context{make({})};
        auto calc = acquire(context);
        CHECK_THROWS_AS(context.commit([] { throw std::runtime_error{"commit broke"}; }), std::runtime_error);
        CHECK(context.phase() == Phase::Committing);
        CHECK_THROWS_AS(calc.call(factor), std::logic_error);
    }
}

TEST_CASE("an acquire that throws reaches the caller when its handles are unpacked in the same statement",
          "[procedure]") {
    auto const state = std::make_shared<morph::procedure::detail::State>();
    morph::procedure::ProcedureContext context{state};
    CHECK(core::async::syncRun(proc_test::unpackTemporaries(context)) == 4);
    state->ended = true;
    // The coroutine's frame lands in memory that holds no zeros, so a handle destroyed without having been made is one
    // that points nowhere.
    {
        std::vector<std::vector<unsigned char>> used;
        for (std::size_t size = 64; size <= 4096; size += 16) {
            used.emplace_back(size, static_cast<unsigned char>(0xAB));
        }
    }
    auto const owners = state.use_count();
    CHECK_THROWS_AS(core::async::syncRun(proc_test::unpackTemporaries(context)), std::logic_error);
    CHECK(state.use_count() == owners);
}

TEST_CASE("acquire returns a plain struct of its handles, in order, for each number of models it takes",
          "[procedure]") {
    // One more than the limit, and none, are refused; every number between has its struct.
    STATIC_REQUIRE_FALSE(proc_test::acquiresCalcs(std::make_index_sequence<0>{}));
    STATIC_REQUIRE_FALSE(proc_test::acquiresCalcs(std::make_index_sequence<morph::procedure::kMaxAcquired + 1>{}));
    STATIC_REQUIRE([]<std::size_t... Less>(std::index_sequence<Less...>) {
        return ((proc_test::acquiresCalcs(std::make_index_sequence<Less + 1>{}) &&
                 proc_test::holdsHandlesInOrder(std::make_index_sequence<Less + 1>{})) &&
                ...);
    }(std::make_index_sequence<morph::procedure::kMaxAcquired>{}));
}

TEST_CASE("an instance that arrives after the stop is given back", "[procedure]") {
    auto const host = std::make_shared<LateHost>();
    // NOLINTNEXTLINE(misc-const-correctness): request_stop is const only in libstdc++.
    core::async::StopSource stop;
    auto const state = std::make_shared<morph::procedure::detail::State>();
    state->host = host;
    state->token = stop.get_token();
    morph::procedure::detail::Lease lease;
    auto attaching = morph::procedure::detail::attach(state, &lease, {});
    attaching.handle().resume();
    REQUIRE(host->attached);
    REQUIRE_FALSE(attaching.done());
    stop.request_stop();
    REQUIRE(attaching.done());
    CHECK_THROWS_AS(attaching.result(), core::async::OperationCancelled);
    CHECK_FALSE(lease.referenced);

    // The host drops the callback once it called it, as a backend does.
    std::exchange(host->attached, nullptr)(
        morph::procedure::detail::SharedRef{.mid = {9}, .holder = nullptr, .created = nullptr}, nullptr);
    CHECK(host->released == std::vector<std::uint64_t>{9});
}

// Mutation: only give the instance back (a client whose attach is queued ahead of the release is handed an instance
// whose creator failed).
TEST_CASE("an instance a stopped acquire created is settled as failed before it is given back", "[procedure]") {
    auto const host = std::make_shared<LateHost>();
    // NOLINTNEXTLINE(misc-const-correctness): request_stop is const only in libstdc++.
    core::async::StopSource stop;
    auto const state = std::make_shared<morph::procedure::detail::State>();
    state->host = host;
    state->token = stop.get_token();
    morph::procedure::detail::Lease lease;
    auto attaching = morph::procedure::detail::attach(state, &lease, {});
    attaching.handle().resume();
    REQUIRE(host->attached);
    stop.request_stop();
    auto const created = std::make_shared<morph::backend::detail::HydrationState>();
    std::exchange(host->attached, nullptr)(
        morph::procedure::detail::SharedRef{.mid = {9}, .holder = nullptr, .created = created}, nullptr);
    CHECK(created->phase.load() == morph::backend::detail::Hydration::poisoned);
    CHECK(host->released == std::vector<std::uint64_t>{9});
}

// Mutation: let a second acquire of an attempt start beside the first (it gets a handle to an instance not gated yet).
TEST_CASE("an acquire beside a running one is refused, and the running one is untouched", "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    REQUIRE(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 71, .amount = 0})) == 0);
    // Held, so the first acquire is still running when the second starts.
    holdAccount(env.exec, client, 71);
    auto const run = watch(procedures.execute(proc_test::PtSideBySide{.id = 71}));
    REQUIRE(pumpUntil(env.exec, [] { return std::ranges::contains(probe().notes(), std::string{"refused"}); }));
    probe().releaseHold->resolve(0);
    REQUIRE(pumpUntil(env.exec, [&] { return run->done(); }));
    REQUIRE(run->error == nullptr);
    CHECK(run->value->first);
    CHECK(run->value->second);
    CHECK(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 71, .amount = 1})) >= 1);
}

// Mutation: let the move's throw leave the call's task (the procedure never resumes and keeps its gate).
TEST_CASE("a call whose result cannot be moved into the reply fails the procedure at its await", "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const run = watch(procedures.execute(proc_test::PtThrowingResult{.id = 72}));
    REQUIRE(pumpUntil(env.exec, [&] { return run->done(); }));
    REQUIRE(holds<std::runtime_error>(run->error));
    BridgeHandler<proc_test::PtAccount, AllowShared> client{*env.bridge, &env.exec};
    CHECK(valueOf(env.exec, client.execute(proc_test::PtDeposit{.id = 72, .amount = 1})) == 1);
}

// Mutation: pass the key on unchecked (an instance is filed under the key that means "no instance").
TEST_CASE("acquire refuses an empty string key", "[procedure]") {
    Local env;
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const run = watch(procedures.execute(proc_test::PtFree{.key = ""}));
    REQUIRE(pumpUntil(env.exec, [&] { return run->done(); }));
    CHECK(holds<std::invalid_argument>(run->error));
    CHECK(valueOf(env.exec, procedures.execute(proc_test::PtFree{.key = "hall"})) == 1);
}

// Mutation: leave the procedures' scheduler out of `stopTimers()` (its callback posts to a pool the host may have
// ended).
TEST_CASE("stopTimers stops the acquire timeout of a server's procedures", "[procedure][remote]") {
    morph::backend::ServerConfig config;
    config.procedures.acquireTimeout = 50ms;
    Remote env{std::move(config)};
    BridgeHandler<proc_test::PtAccount, AllowShared> holder{*env.bridge, &env.exec};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    holdAccount(env.exec, holder, 73);
    auto const run = watch(procedures.execute(proc_test::PtTransfer{.from = 73, .to = 74, .amount = 1}));
    REQUIRE(pumpUntil(env.exec, [] { return probe().attempts.load() == 1; }));
    env.server->stopTimers();
    pumpFor(env.exec, 150ms);
    CHECK_FALSE(run->done());
    probe().releaseHold->resolve(0);
    REQUIRE(pumpUntil(env.exec, [&] { return run->done(); }));
}

TEST_CASE("a pending result settles once, and resumes a coroutine that suspended on no executor where it settles",
          "[procedure]") {
    auto const pending = std::make_shared<morph::procedure::detail::Pending<int>>();
    auto waiting = awaitPending(pending);
    waiting.handle().resume();
    REQUIRE_FALSE(waiting.done());
    CHECK(pending->resolve(5));
    REQUIRE(waiting.done());
    CHECK_FALSE(pending->resolve(6));
    CHECK_FALSE(pending->reject(std::make_exception_ptr(std::runtime_error{"late"})));
    CHECK(waiting.result() == 5);
}

TEST_CASE("a backend torn down while a procedure waits for a gate leaves none of its accounts", "[procedure]") {
    Local env;
    {
        BridgeHandler<proc_test::PtAccount, AllowShared> holder{*env.bridge, &env.exec};
        BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
        REQUIRE(valueOf(env.exec, holder.execute(proc_test::PtDeposit{.id = 412, .amount = 0})) == 0);
        holdAccount(env.exec, holder, 412);
        // 411 is created and held; 412 is waited for.
        static_cast<void>(watch(procedures.execute(proc_test::PtTransfer{.from = 411, .to = 412, .amount = 1})));
        REQUIRE(pumpUntil(env.exec, [] { return probe().constructed.load() == 2; }));
        pumpFor(env.exec, 30ms);
    }
    env.bridge.reset();
    probe().releaseHold->resolve(0);
    REQUIRE(pumpUntil(env.exec, [] { return probe().destroyed.load() == probe().constructed.load(); }));
}

TEST_CASE("a procedure's calls run under the origin the server gave the execute", "[procedure][remote]") {
    Remote env;
    auto const ask = [&](auto const& send) {
        auto answered = std::make_shared<std::promise<std::string>>();
        auto answer = answered->get_future();
        send([answered](std::string const& text) { answered->set_value(text); });
        REQUIRE(answer.wait_for(5s) == std::future_status::ready);
        return morph::wire::decode(answer.get());
    };
    auto const bound = ask([&](auto reply) {
        env.server->handle(morph::wire::encode(morph::wire::makeRegister("morph.Procedures")), std::move(reply));
    });
    REQUIRE(bound.kind == "ok");
    morph::wire::Envelope execute;
    execute.modelType = "morph.Procedures";
    execute.modelId = bound.modelId;
    execute.actionType = "PT_Mixed";
    execute.body = R"({"id":402})";
    auto const ran = ask([&](auto reply) {
        env.server->executeWithOrigin(execute, morph::session::RunOrigin{.kind = "assistant", .text = "do it"},
                                      std::move(reply));
    });
    CHECK(ran.kind == "err");
    auto const notes = probe().notes();
    CHECK(std::ranges::find(notes, "origin assistant") != notes.end());
}

TEST_CASE("an attempt that goes without ending gives back the gates and references it holds, and nothing else",
          "[procedure]") {
    using morph::backend::detail::HydrationState;
    using morph::procedure::detail::Lease;
    morph::exec::ThreadPoolExecutor pool{1};
    auto const host = std::make_shared<LateHost>();
    host->strandsOfPool = std::make_shared<morph::exec::detail::ModelStrands>(pool);
    std::shared_ptr<morph::model::detail::IModelHolder> const holder =
        morph::model::detail::ModelFactory::create<proc_test::PtVault>();
    REQUIRE(holder->actionGate().tryEnter());
    auto const gatedNew = std::make_shared<HydrationState>();
    auto const referencedNew = std::make_shared<HydrationState>();
    auto const releasedNew = std::make_shared<HydrationState>();
    {
        morph::procedure::detail::State state;
        state.host = host;
        auto const lease = [&](std::uint64_t mid, std::shared_ptr<HydrationState> created) -> Lease& {
            auto& added = *state.leases.emplace_back(std::make_unique<Lease>());
            added.mid = {mid};
            added.holder = holder;
            added.created = std::move(created);
            return added;
        };
        auto& gated = lease(1, gatedNew);
        gated.gated = true;
        gated.referenced = true;
        lease(2, referencedNew).referenced = true;
        lease(3, releasedNew);
    }
    // An instance nobody hydrated is not handed on; one the attempt had already given back is left as it was.
    CHECK(gatedNew->poisoned());
    CHECK(referencedNew->poisoned());
    CHECK_FALSE(releasedNew->poisoned());
    CHECK(host->released == std::vector<std::uint64_t>{1, 2});
    auto const deadline = std::chrono::steady_clock::now() + 5s;
    bool entered = false;
    while (!entered && std::chrono::steady_clock::now() < deadline) {
        entered = holder->actionGate().tryEnter();
        std::this_thread::sleep_for(1ms);
    }
    CHECK(entered);
}

TEST_CASE("an account a procedure creates on a server gets the log the server provides, within its instance limit",
          "[procedure][remote][journal]") {
    std::mutex mtx;
    std::vector<std::string> asked;
    morph::backend::ServerConfig config;
    config.limits.maxLiveModels = 3;  // the procedures' own instance and two accounts
    config.logProvider = [&](std::string_view typeId,
                             std::string_view key) -> std::shared_ptr<morph::journal::IActionLog> {
        std::scoped_lock const lock{mtx};
        asked.push_back(std::string{typeId} + "/" + std::string{key});
        if (key == "422") {
            return nullptr;
        }
        return std::make_shared<morph::journal::InMemoryActionLog>(morph::testing::storageOwner());
    };
    Remote env{std::move(config)};
    BridgeHandler<Procedures> procedures{*env.bridge, &env.exec};
    auto const moved =
        valueOf(env.exec, procedures.execute(proc_test::PtTransfer{.from = 421, .to = 422, .amount = 2}));
    CHECK(moved.to == 2);
    std::scoped_lock const lock{mtx};
    CHECK(asked == std::vector<std::string>{"PT_Account/421", "PT_Account/422"});
}
