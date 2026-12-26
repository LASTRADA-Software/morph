// SPDX-License-Identifier: Apache-2.0
//
// Coverage for the ordered action log (issue #3, phase 1): action_log.hpp,
// journal.hpp, and the touched lines in model.hpp/registry.hpp/bridge.hpp —
// Loggable default-on, ActionLogPolicy::coalesce, IModelHolder::attachActionLog/
// recordIfAttached, the two real `Model::execute()` sites (ActionDispatcher's
// runner and Bridge::executeVia's localOp), SessionLog checkpoint/undo, and
// journal::replay.

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/platform/Clock.hpp>
#include <cstdint>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/model.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/journal/action_log_json.hpp>
#include <morph/journal/journal.hpp>
#include <morph/session/session.hpp>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "test_support.hpp"

using SyncExec = morph::testing::InlineExecutor;
using morph::journal::IActionLog;
using morph::journal::InMemoryActionLog;
using morph::journal::LogEntry;
using morph::journal::SessionLog;

// Fully-initialised LogEntry construction — entityKey/payload/result default to
// empty so call sites only spell out what a given test actually cares about.
namespace {
LogEntry makeEntry(std::string modelType, std::string entityKey, std::string actionType, std::string payload = {},
                   std::string result = {}) {
    return LogEntry{
        .seq = 0,
        .modelType = std::move(modelType),
        .entityKey = std::move(entityKey),
        .actionType = std::move(actionType),
        .payload = std::move(payload),
        .result = std::move(result),
        .principal = {},
        .timestampMs = 0,
    };
}
}  // namespace

// ── Test model, registered via the macros (global registry/dispatcher) ─────────
//
// ALDeposit/ALSetNickname default to Loggable::Yes (no 4th macro argument).
// ALGetBalance opts out explicitly — a pure query, the case the design doc
// calls out as the reason the default is "log everything, opt specific actions
// out" rather than the other way around.

struct ALDeposit {
    int amount = 0;
};
struct ALGetBalance {};
struct ALSetNickname {
    std::string name;
};
// Throws when overdrawn -- a rejected action must still leave a journal entry,
// not silence.
struct ALWithdraw {
    int amount = 0;
};

struct ALModel {
    int balance = 0;
    std::string nickname;
    int execute(const ALDeposit& a) {
        balance += a.amount;
        return balance;
    }
    int execute(const ALGetBalance& /*a*/) { return balance; }
    std::string execute(const ALSetNickname& a) {
        nickname = a.name;
        return nickname;
    }
    int execute(const ALWithdraw& a) {
        if (a.amount > balance) {
            throw std::runtime_error("insufficient funds");
        }
        balance -= a.amount;
        return balance;
    }
};

// SetNickname is the "same field edited repeatedly" case — only the latest
// occurrence should survive a checkpoint. Must be visible before the
// BRIDGE_REGISTER_ACTION call below (explicit specialisations must precede the
// point where registerAction<ALModel, ALSetNickname> is implicitly instantiated).
template <>
struct morph::model::ActionLogPolicy<ALSetNickname> {
    static constexpr bool coalesce = true;
};

BRIDGE_REGISTER_MODEL(ALModel, "AL_Model")
BRIDGE_REGISTER_ACTION(ALModel, ALDeposit, "AL_Deposit")
BRIDGE_REGISTER_ACTION(ALModel, ALGetBalance, "AL_GetBalance", ::morph::model::Loggable::No)
BRIDGE_REGISTER_ACTION(ALModel, ALSetNickname, "AL_SetNickname")
BRIDGE_REGISTER_ACTION(ALModel, ALWithdraw, "AL_Withdraw")

// ── Hand-written ActionTraits, no `loggable` member — mirrors test_dispatch_di.cpp.
// Exercises actionLoggable<A>()'s "member absent" branch: defaults to Yes without
// requiring every pre-existing manual ActionTraits specialisation to be touched.

struct ALLegacyAction {
    int x = 0;
};
struct ALLegacyModel {
    int execute(const ALLegacyAction& a) { return a.x; }
};

template <>
struct morph::model::ActionTraits<ALLegacyAction> {
    using Result = int;
    static constexpr std::string_view typeId() { return "AL_LegacyAction"; }
    static std::string toJson(const ALLegacyAction& a) { return R"({"x":)" + std::to_string(a.x) + "}"; }
    static ALLegacyAction fromJson(std::string_view json) {
        ALLegacyAction action{};
        auto pos = json.find(':');
        if (pos != std::string_view::npos) {
            action.x = std::stoi(std::string{json.substr(pos + 1)});
        }
        return action;
    }
    static std::string resultToJson(const int& r) { return std::to_string(r); }
    static int resultFromJson(std::string_view s) { return std::stoi(std::string{s}); }
};
template <>
struct morph::model::ModelTraits<ALLegacyModel> {
    static constexpr std::string_view typeId() { return "AL_LegacyModel"; }
};

// A result this build cannot serialise: resultToJson throws where a real one
// raises ParseError on a glaze write error. Serialisation runs after the model
// has already mutated, so it is the same post-commit failure as a refused
// journal append, with no journal involved.
struct ALUnserialisableAction {
    int amount = 0;
};
struct ALUnserialisableModel {
    int balance = 0;
    int execute(const ALUnserialisableAction& a) {
        balance += a.amount;
        return balance;
    }
};

template <>
struct morph::model::ActionTraits<ALUnserialisableAction> {
    using Result = int;
    static constexpr std::string_view typeId() { return "AL_Unserialisable"; }
    static std::string toJson(const ALUnserialisableAction& a) {
        return R"({"amount":)" + std::to_string(a.amount) + "}";
    }
    static ALUnserialisableAction fromJson(std::string_view json) {
        ALUnserialisableAction action{};
        auto pos = json.find(':');
        if (pos != std::string_view::npos) {
            action.amount = std::stoi(std::string{json.substr(pos + 1)});
        }
        return action;
    }
    static std::string resultToJson(const int& /*r*/) {
        throw morph::model::detail::ParseError{"result will not serialise"};
    }
    static int resultFromJson(std::string_view s) { return std::stoi(std::string{s}); }
};
template <>
struct morph::model::ModelTraits<ALUnserialisableModel> {
    static constexpr std::string_view typeId() { return "AL_UnserialisableModel"; }
};

// A sink that refuses to record a success.
//
// `IActionLog::append` must throw when the entry did not reach the backend --
// the return type is `void`, so there is no other channel -- and `FileActionLog`
// does exactly that from eighteen sites; a full disk or a revoked permission
// reaches it in production. The refusal is aimed at `Outcome::Succeeded` only, so
// one sink proves both halves at once: that a committed action is not misreported
// as rejected, and that a genuinely rejected one still records `Outcome::Failed`.
namespace {
class SuccessRefusingLog : public IActionLog {
public:
    void append(LogEntry entry) override {
        std::scoped_lock const lock{_mtx};
        _offered.push_back(entry);
        if (entry.outcome == morph::journal::Outcome::Succeeded) {
            throw std::runtime_error("journal sink unavailable");
        }
        entry.seq = ++_seq;
        _stored.push_back(std::move(entry));
    }

    void flush() override {}

    [[nodiscard]] std::vector<LogEntry> entries(std::string_view entityKey = {}) const override {
        std::scoped_lock const lock{_mtx};
        if (entityKey.empty()) {
            return _stored;
        }
        std::vector<LogEntry> out;
        for (const auto& entry : _stored) {
            if (entry.entityKey == entityKey) {
                out.push_back(entry);
            }
        }
        return out;
    }

    /// Every entry the framework asked this sink to record, including the ones it
    /// refused -- the stronger of the two views, because it also catches a Failed
    /// entry that was offered and then dropped rather than never written.
    [[nodiscard]] std::vector<LogEntry> offered() const {
        std::scoped_lock const lock{_mtx};
        return _offered;
    }

private:
    mutable std::mutex _mtx;
    std::vector<LogEntry> _stored;
    std::vector<LogEntry> _offered;
    std::uint64_t _seq = 0;
};

// What a caller actually learned from one execution: the dynamic type it saw,
// and the strings it could read off it.
struct Reported {
    bool recordingError = false;
    std::string what;
    std::string cause;
    std::string result;
};

Reported reportedFrom(const std::exception_ptr& eptr) {
    Reported seen;
    try {
        std::rethrow_exception(eptr);
    } catch (const morph::model::ActionRecordingError& err) {
        seen.recordingError = true;
        seen.what = err.what();
        seen.cause = err.cause();
        seen.result = err.result();
    } catch (const std::exception& exc) {
        seen.what = exc.what();
    }
    return seen;
}

template <typename Fn>
Reported reportedFromCall(Fn&& call) {
    try {
        std::forward<Fn>(call)();
    } catch (...) {
        return reportedFrom(std::current_exception());
    }
    return Reported{};
}
}  // namespace

// A model that reads morph::journal::isReplaying() from inside execute() --
// the shape Phase 6's rules engine will use to suppress rule evaluation.
struct RMModel {
    bool sawReplayingDuringExecute = false;
    int execute(const ALDeposit& a) {
        sawReplayingDuringExecute = morph::journal::isReplaying();
        return a.amount;
    }
};
template <>
struct morph::model::ModelTraits<RMModel> {
    static constexpr std::string_view typeId() { return "RM_Model"; }
};

// ── InMemoryActionLog ────────────────────────────────────────────────────────

TEST_CASE("morph::journal::InMemoryActionLog: append assigns increasing seq, preserves order", "[action_log]") {
    InMemoryActionLog log{morph::testing::storageOwner()};
    log.append(makeEntry("M", "", "A1"));
    log.append(makeEntry("M", "", "A2"));
    auto all = log.entries();
    REQUIRE(all.size() == 2);
    REQUIRE(all[0].actionType == "A1");
    REQUIRE(all[0].seq == 1);
    REQUIRE(all[1].actionType == "A2");
    REQUIRE(all[1].seq == 2);
}

TEST_CASE("morph::journal::InMemoryActionLog: entries(entityKey) filters, empty key returns all", "[action_log]") {
    InMemoryActionLog log{morph::testing::storageOwner()};
    log.append(makeEntry("M", "acct-1", "A"));
    log.append(makeEntry("M", "acct-2", "A"));
    log.append(makeEntry("M", "acct-1", "B"));

    REQUIRE(log.entries().size() == 3);
    auto acct1 = log.entries("acct-1");
    REQUIRE(acct1.size() == 2);
    REQUIRE(acct1[0].actionType == "A");
    REQUIRE(acct1[1].actionType == "B");
    REQUIRE(log.entries("no-such-account").empty());
}

TEST_CASE("morph::journal::InMemoryActionLog: flush is a callable no-op", "[action_log]") {
    InMemoryActionLog log{morph::testing::storageOwner()};
    log.append(makeEntry("M", "", "A"));
    log.flush();
    REQUIRE(log.entries().size() == 1);
}

// ── Loggable default / opt-out, actionLoggable<A>() ─────────────────────────

TEST_CASE("Loggable: macro defaults to Yes, explicit 4th argument opts out", "[action_log][loggable]") {
    STATIC_REQUIRE(morph::model::ActionTraits<ALDeposit>::loggable == morph::model::Loggable::Yes);
    STATIC_REQUIRE(morph::model::ActionTraits<ALSetNickname>::loggable == morph::model::Loggable::Yes);
    STATIC_REQUIRE(morph::model::ActionTraits<ALGetBalance>::loggable == morph::model::Loggable::No);
}

TEST_CASE("actionLoggable<A>(): defaults to Yes when ActionTraits has no loggable member", "[action_log][loggable]") {
    // Runtime REQUIRE (not STATIC_REQUIRE) so the call is actually emitted and
    // instrumented — a compile-time-only check would never show up in coverage.
    auto legacy = morph::model::detail::actionLoggable<ALLegacyAction>();
    auto deposit = morph::model::detail::actionLoggable<ALDeposit>();
    auto getBalance = morph::model::detail::actionLoggable<ALGetBalance>();
    REQUIRE(legacy == morph::model::Loggable::Yes);
    REQUIRE(deposit == morph::model::Loggable::Yes);
    REQUIRE(getBalance == morph::model::Loggable::No);
}

// ── IModelHolder::attachActionLog / hasActionLog / recordIfAttached ─────────

TEST_CASE("IModelHolder: recordIfAttached is a no-op with no log attached", "[action_log][holder]") {
    auto holder = morph::model::detail::ModelFactory::create<ALModel>();
    REQUIRE_FALSE(holder->hasActionLog());
    holder->recordIfAttached(makeEntry("AL_Model", "", "AL_Deposit"));  // must not throw
    SUCCEED("no crash with no log attached");
}

TEST_CASE("IModelHolder: attachActionLog stamps entityKey and timestamp automatically", "[action_log][holder]") {
    auto holder = morph::model::detail::ModelFactory::create<ALModel>();
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(log, "acct-42");
    REQUIRE(holder->hasActionLog());

    holder->recordIfAttached(makeEntry("AL_Model", "", "AL_Deposit", "{\"amount\":5}", "5"));

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0].entityKey == "acct-42");
    REQUIRE(entries[0].payload == "{\"amount\":5}");
    REQUIRE(entries[0].result == "5");
    REQUIRE(entries[0].principal.empty());
    REQUIRE(entries[0].timestampMs > 0);
}

TEST_CASE("IModelHolder: recordIfAttached stamps timestampMs from the clock given to attachActionLog",
          "[action_log][holder]") {
    auto holder = morph::model::detail::ModelFactory::create<ALModel>();
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    core::platform::ManualWallClock clock{std::chrono::system_clock::time_point{std::chrono::milliseconds{1'000}}};
    holder->attachActionLog(log, "acct-clock", clock);

    holder->recordIfAttached(makeEntry("AL_Model", "", "AL_Deposit"));
    clock.advance(std::chrono::milliseconds{250});
    holder->recordIfAttached(makeEntry("AL_Model", "", "AL_Deposit"));

    auto entries = log->entries();
    REQUIRE(entries.size() == 2);
    REQUIRE(entries[0].timestampMs == 1'000);
    REQUIRE(entries[1].timestampMs == 1'250);
}

// ── ModelHolder<Model>::onActionLogAttached forwarding ──────────────────────
//
// ALModel above has no model-level attachActionLog of its own, so every test
// above exercises only the ModelLevelActionLogAttachable<Model> == false arm
// of ModelHolder<Model>::onActionLogAttached's `if constexpr`. ALLoggingModel
// declares one matching the concept's exact shape, to exercise the == true
// arm: IModelHolder::attachActionLog forwarding log/contextKey to the
// wrapped model's own attachActionLog, the mechanism a keyed/shared model
// needs to read its own journal back for an
// activity-stream-shaped view, since the type-erased holder's _actionLog is
// otherwise never visible to Model::execute() itself.

struct ALLoggingDeposit {
    int amount = 0;
};

struct ALLoggingModel {
    std::shared_ptr<IActionLog> log;
    std::string contextKey;
    int callCount = 0;

    void attachActionLog(std::shared_ptr<IActionLog> attachedLog, std::string attachedContextKey) {
        log = std::move(attachedLog);
        contextKey = std::move(attachedContextKey);
        ++callCount;
    }

    int execute(const ALLoggingDeposit& a) { return a.amount; }
};

BRIDGE_REGISTER_MODEL(ALLoggingModel, "AL_LoggingModel")
BRIDGE_REGISTER_ACTION(ALLoggingModel, ALLoggingDeposit, "AL_LoggingDeposit")

TEST_CASE(
    "ModelHolder<Model>::onActionLogAttached forwards to a model-level attachActionLog when the model "
    "declares one matching ModelLevelActionLogAttachable",
    "[action_log][holder]") {
    static_assert(morph::model::detail::ModelLevelActionLogAttachable<ALLoggingModel>);
    static_assert(!morph::model::detail::ModelLevelActionLogAttachable<ALModel>);

    auto holder = morph::model::detail::ModelFactory::create<ALLoggingModel>();
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(log, "board-7");

    // The holder's own auto-append state (recordIfAttached/hasActionLog)
    // still works exactly as before -- this hook adds a second, independent
    // forward, it doesn't replace the holder's own bookkeeping.
    REQUIRE(holder->hasActionLog());

    auto& typed = static_cast<morph::model::detail::ModelHolder<ALLoggingModel>&>(*holder);
    REQUIRE(typed.model.callCount == 1);
    REQUIRE(typed.model.log == log);
    REQUIRE(typed.model.contextKey == "board-7");
}

TEST_CASE(
    "IModelHolder::onActionLogAttached: the no-op default runs when a holder wraps a model with no "
    "model-level attachActionLog",
    "[action_log][holder]") {
    // ALModel doesn't declare attachActionLog, so ModelHolder<ALModel>::
    // onActionLogAttached resolves its `if constexpr` false and never calls
    // into the model -- attachActionLog must still succeed and populate the
    // holder's own state exactly as it did before this hook existed.
    auto holder = morph::model::detail::ModelFactory::create<ALModel>();
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    REQUIRE_NOTHROW(holder->attachActionLog(log, "acct-noop"));
    REQUIRE(holder->hasActionLog());
}

TEST_CASE("IModelHolder: recordIfAttached captures the active session principal", "[action_log][holder]") {
    auto holder = morph::model::detail::ModelFactory::create<ALModel>();
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(log, "acct-7");

    ::morph::session::Context ctx;
    ctx.principal = "alice";
    {
        ::morph::session::detail::ScopedContext scoped{ctx};
        holder->recordIfAttached(makeEntry("AL_Model", "", "AL_Deposit"));
    }
    holder->recordIfAttached(makeEntry("AL_Model", "", "AL_Deposit"));  // outside the scope

    auto entries = log->entries();
    REQUIRE(entries.size() == 2);
    REQUIRE(entries[0].principal == "alice");
    REQUIRE(entries[1].principal.empty());
}

// ── ActionDispatcher: the server-side execution site (registry.hpp) ────────
//
// This is the exact code path RemoteServer::dispatchExecute uses for every
// remote/Qt topology — exercised directly here (isolated dispatcher/registry,
// matching test_dispatch_di.cpp's style) rather than through a live socket.

TEST_CASE("ActionDispatcher: records loggable actions, skips opted-out ones, tracks coalesce",
          "[action_log][dispatch]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    dispatcher.registerAction<ALModel, ALGetBalance>("AL_Model", "AL_GetBalance");
    dispatcher.registerAction<ALModel, ALSetNickname>("AL_Model", "AL_SetNickname");

    REQUIRE_FALSE(dispatcher.coalesce("AL_Model", "AL_Deposit"));
    REQUIRE(dispatcher.coalesce("AL_Model", "AL_SetNickname"));
    REQUIRE_FALSE(dispatcher.coalesce("AL_Model", "no-such-action"));

    auto holder = registry.create("AL_Model");
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(log, "acct-1");

    auto depositJson = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 10});
    REQUIRE(dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, depositJson) == "10");
    REQUIRE(dispatcher.dispatch("AL_Model", "AL_GetBalance", *holder, "{}") == "10");

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);  // GetBalance opted out — not recorded
    REQUIRE(entries[0].modelType == "AL_Model");
    REQUIRE(entries[0].actionType == "AL_Deposit");
    REQUIRE(entries[0].entityKey == "acct-1");
    REQUIRE(entries[0].payload == depositJson);
    REQUIRE(entries[0].result == "10");
    REQUIRE(entries[0].outcome == morph::journal::Outcome::Succeeded);
    REQUIRE(entries[0].error.empty());
}

TEST_CASE("ActionDispatcher: dispatch against a holder with no log attached does not crash",
          "[action_log][dispatch]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    auto holder = registry.create("AL_Model");
    REQUIRE_FALSE(holder->hasActionLog());
    auto depositJson = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 3});
    REQUIRE(dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, depositJson) == "3");
}

TEST_CASE("ActionDispatcher: records outcome=Failed with error text when Model::execute throws, still rethrows",
          "[action_log][dispatch][issue23]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALWithdraw>("AL_Model", "AL_Withdraw");

    auto holder = registry.create("AL_Model");
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(log, "acct-fail");

    auto withdrawJson = morph::model::ActionTraits<ALWithdraw>::toJson(ALWithdraw{.amount = 50});
    REQUIRE_THROWS_AS(dispatcher.dispatch("AL_Model", "AL_Withdraw", *holder, withdrawJson), std::runtime_error);

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);  // the rejected attempt is still journaled
    REQUIRE(entries[0].modelType == "AL_Model");
    REQUIRE(entries[0].actionType == "AL_Withdraw");
    REQUIRE(entries[0].entityKey == "acct-fail");
    REQUIRE(entries[0].payload == withdrawJson);
    REQUIRE(entries[0].result.empty());
    REQUIRE(entries[0].outcome == morph::journal::Outcome::Failed);
    REQUIRE(entries[0].error == "insufficient funds");
}

TEST_CASE("ActionDispatcher: runner records for hand-written ActionTraits with no loggable member",
          "[action_log][dispatch]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALLegacyModel>("AL_LegacyModel");
    dispatcher.registerAction<ALLegacyModel, ALLegacyAction>("AL_LegacyModel", "AL_LegacyAction");

    auto holder = registry.create("AL_LegacyModel");
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(log, "legacy-1");

    REQUIRE(dispatcher.dispatch("AL_LegacyModel", "AL_LegacyAction", *holder, R"({"x":9})") == "9");
    REQUIRE(log->entries().size() == 1);
}

// ── Bridge::executeVia's localOp — the local-mode execution site (bridge.hpp) ──

TEST_CASE("Bridge/LocalBackend: local-mode execution records loggable actions, skips opted-out ones",
          "[action_log][bridge]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};

    auto log = std::make_shared<InMemoryActionLog>(cbExec);
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "AL_Model";
    binding->modelFactory = [log] {
        auto holder = morph::model::detail::ModelFactory::create<ALModel>();
        holder->attachActionLog(log, "acct-99");
        return holder;
    };
    morph::bridge::BridgeHandler<ALModel> handler{bridge, &cbExec, binding};

    std::atomic<int> depositResult{-1};
    handler.execute(ALDeposit{.amount = 20})
        .then([&](int v) { depositResult.store(v); })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return depositResult.load() != -1; }));
    REQUIRE(depositResult.load() == 20);

    std::atomic<int> balanceResult{-1};
    handler.execute(ALGetBalance{})
        .then([&](int v) { balanceResult.store(v); })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return balanceResult.load() != -1; }));

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);  // GetBalance opted out
    REQUIRE(entries[0].actionType == "AL_Deposit");
    REQUIRE(entries[0].entityKey == "acct-99");
    REQUIRE(entries[0].payload == R"({"amount":20})");
}

TEST_CASE("Bridge/LocalBackend: local-mode execution records outcome=Failed when Model::execute throws",
          "[action_log][bridge][issue23]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};

    auto log = std::make_shared<InMemoryActionLog>(cbExec);
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "AL_Model";
    binding->modelFactory = [log] {
        auto holder = morph::model::detail::ModelFactory::create<ALModel>();
        holder->attachActionLog(log, "acct-fail-local");
        return holder;
    };
    morph::bridge::BridgeHandler<ALModel> handler{bridge, &cbExec, binding};

    std::atomic<bool> errored{false};
    handler.execute(ALWithdraw{.amount = 50}).then([&](int) {}).onError([&](const std::exception_ptr&) {
        errored.store(true);
    });
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return errored.load(); }));

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);  // the rejected attempt is still journaled
    REQUIRE(entries[0].actionType == "AL_Withdraw");
    REQUIRE(entries[0].entityKey == "acct-fail-local");
    REQUIRE(entries[0].payload == R"({"amount":50})");
    REQUIRE(entries[0].result.empty());
    REQUIRE(entries[0].outcome == morph::journal::Outcome::Failed);
    REQUIRE(entries[0].error == "insufficient funds");
}

// The journal's payload is the text each path holds: the server's runner records the body as it was received, the
// in-process path the action's own JSON, also for a body it decoded from JSON itself.
// Mutations: record toJson(action) in runHandler (the spaced body comes back compacted); record an empty payload in
// localOp (the in-process entries are empty).
TEST_CASE("journal payload: the server records the received body, the in-process path the action's JSON",
          "[action_log][dispatch][bridge]") {
    std::string_view const spacedDeposit = R"({ "amount" : 7 })";
    std::string_view const spacedWithdraw = R"({ "amount" : 500 })";

    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    dispatcher.registerAction<ALModel, ALWithdraw>("AL_Model", "AL_Withdraw");
    auto holder = registry.create("AL_Model");
    auto serverLog = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(serverLog, "acct-server");
    REQUIRE(dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, spacedDeposit) == "7");
    REQUIRE_THROWS_AS(dispatcher.dispatch("AL_Model", "AL_Withdraw", *holder, spacedWithdraw), std::runtime_error);
    auto const served = serverLog->entries();
    REQUIRE(served.size() == 2);
    CHECK(served[0].payload == spacedDeposit);
    CHECK(served[0].outcome == morph::journal::Outcome::Succeeded);
    CHECK(served[1].payload == spacedWithdraw);
    CHECK(served[1].outcome == morph::journal::Outcome::Failed);

    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    auto localLog = std::make_shared<InMemoryActionLog>(cbExec);
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "AL_Model";
    binding->modelFactory = [localLog] {
        auto local = morph::model::detail::ModelFactory::create<ALModel>();
        local->attachActionLog(localLog, "acct-local");
        return local;
    };
    morph::bridge::BridgeHandler<ALModel> handler{bridge, &cbExec, binding};
    std::atomic<int> settled{0};
    handler.executeJson("AL_Deposit", spacedDeposit)
        .then([&](const std::string&) { ++settled; })
        .onError([&](const std::exception_ptr&) { ++settled; });
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return settled.load() == 1; }));
    handler.executeJson("AL_Withdraw", spacedWithdraw)
        .then([&](const std::string&) { ++settled; })
        .onError([&](const std::exception_ptr&) { ++settled; });
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return settled.load() == 2; }));
    auto const local = localLog->entries();
    REQUIRE(local.size() == 2);
    CHECK(local[0].payload == R"({"amount":7})");
    CHECK(local[0].outcome == morph::journal::Outcome::Succeeded);
    CHECK(local[1].payload == R"({"amount":500})");
    CHECK(local[1].outcome == morph::journal::Outcome::Failed);
}

// ── A refused recording is not an execution failure ──────────────────────────

TEST_CASE("ActionDispatcher: a sink that refuses the success append does not report the action as failed",
          "[action_log][dispatch]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    auto holder = registry.create("AL_Model");
    auto log = std::make_shared<SuccessRefusingLog>();
    holder->attachActionLog(log, "acct-sink-down");

    auto depositJson = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 10});
    auto seen = reportedFromCall([&] { dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, depositJson); });

    // The mutation is durable. That was never in question -- what the caller is
    // told about it is.
    REQUIRE(holder->into<ALModel>().balance == 10);

    // 1. The caller learns the action ran and was not recorded, as a distinct
    //    type carrying the committed result -- not as the model refusing the
    //    write, and not as the sink's bare message.
    REQUIRE(seen.recordingError);
    REQUIRE(seen.what == "action executed but was not recorded: journal sink unavailable");
    REQUIRE(seen.cause == "journal sink unavailable");
    REQUIRE(seen.result == "10");

    // 2. No Outcome::Failed entry exists for the committed mutation -- none
    //    stored, and none even offered to the sink.
    REQUIRE(log->entries().empty());
    REQUIRE(log->offered().size() == 1);
    REQUIRE(log->offered()[0].outcome == morph::journal::Outcome::Succeeded);
    for (const auto& entry : log->offered()) {
        REQUIRE(entry.outcome != morph::journal::Outcome::Failed);
    }
}

TEST_CASE("ActionDispatcher: a genuine Model::execute throw still records Outcome::Failed with the model's message",
          "[action_log][dispatch]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALWithdraw>("AL_Model", "AL_Withdraw");

    auto holder = registry.create("AL_Model");
    // The same refusing sink: it accepts Failed appends, so the only thing that
    // can change this outcome is the framework deciding a rejected action is a
    // recording problem.
    auto log = std::make_shared<SuccessRefusingLog>();
    holder->attachActionLog(log, "acct-refusing");

    auto withdrawJson = morph::model::ActionTraits<ALWithdraw>::toJson(ALWithdraw{.amount = 50});
    auto seen = reportedFromCall([&] { dispatcher.dispatch("AL_Model", "AL_Withdraw", *holder, withdrawJson); });

    // 3. The regression this fix could easily cause: a rejected action must
    //    still surface the model's own exception, unwrapped.
    REQUIRE_FALSE(seen.recordingError);
    REQUIRE(seen.what == "insufficient funds");

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0].outcome == morph::journal::Outcome::Failed);
    REQUIRE(entries[0].error == "insufficient funds");
    REQUIRE(entries[0].result.empty());
}

TEST_CASE("ActionDispatcher: a result that will not serialise is not recorded as a rejected action",
          "[action_log][dispatch]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALUnserialisableModel>("AL_UnserialisableModel");
    dispatcher.registerAction<ALUnserialisableModel, ALUnserialisableAction>("AL_UnserialisableModel",
                                                                             "AL_Unserialisable");

    auto holder = registry.create("AL_UnserialisableModel");
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(log, "acct-unserialisable");

    auto seen = reportedFromCall(
        [&] { dispatcher.dispatch("AL_UnserialisableModel", "AL_Unserialisable", *holder, R"({"amount":7})"); });

    REQUIRE(holder->into<ALUnserialisableModel>().balance == 7);
    REQUIRE(seen.recordingError);
    REQUIRE(seen.cause == "result will not serialise");
    // No result survived serialisation, so there is none to hand back and none
    // to record: a Succeeded entry carries the result by definition, so the
    // entry is omitted rather than written empty.
    REQUIRE(seen.result.empty());
    REQUIRE(log->entries().empty());
}

TEST_CASE("Bridge/LocalBackend: a sink that refuses the success append does not report the action as failed",
          "[action_log][bridge]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};

    auto log = std::make_shared<SuccessRefusingLog>();
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "AL_Model";
    binding->modelFactory = [log] {
        auto holder = morph::model::detail::ModelFactory::create<ALModel>();
        holder->attachActionLog(log, "acct-sink-down-local");
        return holder;
    };
    morph::bridge::BridgeHandler<ALModel> handler{bridge, &cbExec, binding};

    std::exception_ptr failure;
    std::atomic<bool> settled{false};
    handler.execute(ALDeposit{.amount = 10})
        .then([&](int) { settled.store(true); })
        .onError([&](const std::exception_ptr& eptr) {
            failure = eptr;
            settled.store(true);
        });
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return settled.load(); }));
    REQUIRE(failure);
    auto seen = reportedFrom(failure);

    REQUIRE(seen.recordingError);
    REQUIRE(seen.what == "action executed but was not recorded: journal sink unavailable");
    REQUIRE(seen.cause == "journal sink unavailable");
    REQUIRE(seen.result == "10");

    // The mutation committed: ALGetBalance is Loggable::No, so it reads the same
    // instance back without the sink ever being asked.
    std::atomic<int> balance{-1};
    handler.execute(ALGetBalance{}).then([&](int v) { balance.store(v); }).onError([](const std::exception_ptr&) {});
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return balance.load() != -1; }));
    REQUIRE(balance.load() == 10);

    REQUIRE(log->entries().empty());
    REQUIRE(log->offered().size() == 1);
    for (const auto& entry : log->offered()) {
        REQUIRE(entry.outcome != morph::journal::Outcome::Failed);
    }
}

TEST_CASE("Bridge/LocalBackend: a genuine Model::execute throw still records Outcome::Failed with the model's message",
          "[action_log][bridge]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};

    auto log = std::make_shared<SuccessRefusingLog>();
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "AL_Model";
    binding->modelFactory = [log] {
        auto holder = morph::model::detail::ModelFactory::create<ALModel>();
        holder->attachActionLog(log, "acct-refusing-local");
        return holder;
    };
    morph::bridge::BridgeHandler<ALModel> handler{bridge, &cbExec, binding};

    std::exception_ptr failure;
    std::atomic<bool> settled{false};
    handler.execute(ALWithdraw{.amount = 50})
        .then([&](int) { settled.store(true); })
        .onError([&](const std::exception_ptr& eptr) {
            failure = eptr;
            settled.store(true);
        });
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return settled.load(); }));
    REQUIRE(failure);
    auto seen = reportedFrom(failure);

    REQUIRE_FALSE(seen.recordingError);
    REQUIRE(seen.what == "insufficient funds");

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0].actionType == "AL_Withdraw");
    REQUIRE(entries[0].entityKey == "acct-refusing-local");
    REQUIRE(entries[0].outcome == morph::journal::Outcome::Failed);
    REQUIRE(entries[0].error == "insufficient funds");
    REQUIRE(entries[0].result.empty());
}

TEST_CASE("Bridge/LocalBackend: local-mode execution without an attached log does not crash", "[action_log][bridge]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<ALModel> handler{bridge, &cbExec};  // default factory — no log

    std::atomic<int> result{-1};
    handler.execute(ALDeposit{.amount = 4})
        .then([&](int v) { result.store(v); })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return result.load() != -1; }));
    REQUIRE(result.load() == 4);
}

// ── SimulatedRemoteBackend: recording never happens on the client side ─────
//
// SimulatedRemoteBackend::registerModel's factory parameter is documented as
// ignored — the server's own ModelRegistryFactory constructs the instance.
// This proves that guarantee holds for logging specifically: a log attached
// via the client's HandlerBinding factory is never populated, because the
// factory itself is never even invoked for a remote backend.

TEST_CASE("SimulatedRemoteBackend: client-side factory (and its attached log) is never invoked",
          "[action_log][remote]") {
    morph::exec::MainThreadExecutor cbExec;

    morph::model::detail::ModelRegistryFactory serverRegistry;
    morph::model::detail::ActionDispatcher serverDispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    serverRegistry.registerModel<ALModel>("AL_Model");
    serverDispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverDispatcher, serverRegistry);
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), cbExec};

    std::atomic<bool> factoryCalled{false};
    auto clientLog = std::make_shared<InMemoryActionLog>(cbExec);
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "AL_Model";
    binding->modelFactory = [&factoryCalled, clientLog] {
        factoryCalled.store(true);
        auto holder = morph::model::detail::ModelFactory::create<ALModel>();
        holder->attachActionLog(clientLog, "acct-client");
        return holder;
    };
    morph::bridge::BridgeHandler<ALModel> handler{bridge, &cbExec, binding};

    std::atomic<int> result{-1};
    handler.execute(ALDeposit{.amount = 7})
        .then([&](int v) { result.store(v); })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return result.load() != -1; }));
    REQUIRE(result.load() == 7);  // executed correctly, server-side, with no log attached there

    REQUIRE_FALSE(factoryCalled.load());
    REQUIRE(clientLog->entries().empty());
}

// ── journal::replay ──────────────────────────────────────────────────────────

TEST_CASE("journal::replay: reconstructs state by re-executing entries in order", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    std::vector<LogEntry> entries{
        makeEntry("AL_Model", "", "AL_Deposit",
                  morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 10})),
        makeEntry("AL_Model", "", "AL_Deposit", morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 5})),
    };

    auto holder = morph::journal::replay("AL_Model", entries, registry, dispatcher);
    REQUIRE(holder->into<ALModel>().balance == 15);
}

TEST_CASE("journal::replay: skips Failed entries instead of re-dispatching them", "[action_log][journal][issue23]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    dispatcher.registerAction<ALModel, ALWithdraw>("AL_Model", "AL_Withdraw");

    auto depositEntry = makeEntry("AL_Model", "", "AL_Deposit",
                                  morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 10}));
    // A Failed entry for an over-large withdrawal: if replay() dispatched this
    // (instead of skipping it), ALModel::execute would throw the very same
    // "insufficient funds" again, aborting reconstruction.
    auto failedWithdraw = makeEntry("AL_Model", "", "AL_Withdraw",
                                    morph::model::ActionTraits<ALWithdraw>::toJson(ALWithdraw{.amount = 999}));
    failedWithdraw.outcome = morph::journal::Outcome::Failed;
    failedWithdraw.error = "insufficient funds";

    std::vector<LogEntry> entries{depositEntry, failedWithdraw};

    std::unique_ptr<morph::model::detail::IModelHolder> holder;
    REQUIRE_NOTHROW(holder = morph::journal::replay("AL_Model", entries, registry, dispatcher));
    REQUIRE(holder->into<ALModel>().balance == 10);  // only the successful deposit was replayed
}

TEST_CASE("journal::replay: propagates the registry's unknown-model error", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    REQUIRE_THROWS_AS(morph::journal::replay("NoSuchModel", {}, registry, dispatcher), std::runtime_error);
}

// ── journal::SessionLog ──────────────────────────────────────────────────────

TEST_CASE("SessionLog: append/entries/flush behave like InMemoryActionLog", "[action_log][journal]") {
    SessionLog log{morph::testing::storageOwner()};
    log.append(makeEntry("M", "e1", "A"));
    log.append(makeEntry("M", "e2", "A"));
    log.flush();
    REQUIRE(log.entries().size() == 2);
    REQUIRE(log.entries("e1").size() == 1);
    REQUIRE(log.entries("nope").empty());
}

TEST_CASE("SessionLog::checkpoint: coalesces consecutive occurrences by (modelType, entityKey, actionType)",
          "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    dispatcher.registerAction<ALModel, ALSetNickname>("AL_Model", "AL_SetNickname");

    SessionLog session{morph::testing::storageOwner()};
    session.append(makeEntry("AL_Model", "acct-1", "AL_Deposit", "", "10"));
    session.append(makeEntry("AL_Model", "acct-1", "AL_SetNickname", "", "bob"));
    session.append(makeEntry("AL_Model", "acct-2", "AL_Deposit", "", "1"));  // another instance's change is no matter
    session.append(makeEntry("AL_Model", "acct-1", "AL_SetNickname", "", "bobby"));
    session.append(makeEntry("AL_Model", "acct-1", "AL_Deposit", "", "15"));

    InMemoryActionLog durable{morph::testing::storageOwner()};
    session.checkpoint(durable, dispatcher);

    auto out = durable.entries();
    REQUIRE(out.size() == 4);
    REQUIRE(out[0].result == "10");
    REQUIRE(out[1].actionType == "AL_SetNickname");
    REQUIRE(out[1].result == "bobby");  // the latest occurrence, in the place of the run
    REQUIRE(out[2].entityKey == "acct-2");
    REQUIRE(out[3].result == "15");
}

// Mutation: coalesce every occurrence of the action (the second name is recorded before the deposit it followed, and a
// replay of an action between them reads another state than the live one did).
TEST_CASE("SessionLog::checkpoint: a change between two occurrences keeps both, each in its place",
          "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    dispatcher.registerAction<ALModel, ALSetNickname>("AL_Model", "AL_SetNickname");
    std::string between = "AL_Model";
    std::string entity = "acct-1";
    SECTION("the instance's own action") {}
    SECTION("a procedure, which may change any instance") {
        between = std::string{morph::procedure::detail::kProceduresTypeId};
        entity = "";
    }
    SessionLog session{morph::testing::storageOwner()};
    session.append(makeEntry("AL_Model", "acct-1", "AL_SetNickname", "", "bob"));
    session.append(makeEntry(between, entity, "AL_Deposit", "", "15"));
    session.append(makeEntry("AL_Model", "acct-1", "AL_SetNickname", "", "bobby"));
    InMemoryActionLog durable{morph::testing::storageOwner()};
    session.checkpoint(durable, dispatcher);
    auto const out = durable.entries();
    REQUIRE(out.size() == 3);
    CHECK(out[0].result == "bob");
    CHECK(out[1].result == "15");
    CHECK(out[2].result == "bobby");
}

// Coalescing keeps "the latest occurrence" of a change. A Failed attempt is not
// a change, so it may never be the occurrence that displaces one; each case is
// an ordering of Succeeded and Failed entries under one coalescing key.
TEST_CASE("SessionLog::checkpoint: a Failed attempt never coalesces away a Succeeded entry", "[action_log][journal]") {
    using morph::journal::Outcome;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALSetNickname>("AL_Model", "AL_SetNickname");

    auto const nick = [](const std::string& name, Outcome outcome) {
        auto entry = makeEntry("AL_Model", "acct-1", "AL_SetNickname",
                               morph::model::ActionTraits<ALSetNickname>::toJson(ALSetNickname{.name = name}));
        entry.outcome = outcome;
        if (outcome == Outcome::Failed) {
            entry.error = "refused";
        } else {
            entry.result = '"' + name + '"';
        }
        return entry;
    };
    auto const describe = [](const std::vector<LogEntry>& entries) {
        std::vector<std::string> out;
        for (const auto& entry : entries) {
            auto const decoded = morph::model::ActionTraits<ALSetNickname>::fromJson(entry.payload);
            out.push_back(decoded.name + (entry.outcome == Outcome::Failed ? " failed" : ""));
        }
        return out;
    };
    struct Shape {
        const char* name;
        std::vector<LogEntry> history;
        std::vector<std::string> forwarded;
        std::string nicknameAfterReplay;
    };
    std::vector<Shape> const shapes{
        {.name = "Succeeded then Failed",
         .history = {nick("bob", Outcome::Succeeded), nick("", Outcome::Failed)},
         .forwarded = {"bob", " failed"},
         .nicknameAfterReplay = "bob"},
        {.name = "Failed then Succeeded",
         .history = {nick("x", Outcome::Failed), nick("bob", Outcome::Succeeded)},
         .forwarded = {"x failed", "bob"},
         .nicknameAfterReplay = "bob"},
        {.name = "Succeeded, Failed, Succeeded",
         .history = {nick("bob", Outcome::Succeeded), nick("", Outcome::Failed), nick("alice", Outcome::Succeeded)},
         .forwarded = {"alice", " failed"},
         .nicknameAfterReplay = "alice"},
        {.name = "two Failed",
         .history = {nick("x", Outcome::Failed), nick("y", Outcome::Failed)},
         .forwarded = {"x failed", "y failed"},
         .nicknameAfterReplay = ""},
        {.name = "two Succeeded",
         .history = {nick("bob", Outcome::Succeeded), nick("alice", Outcome::Succeeded)},
         .forwarded = {"alice"},
         .nicknameAfterReplay = "alice"},
    };
    for (const auto& shape : shapes) {
        INFO("history: " << shape.name);
        SessionLog session{morph::testing::storageOwner()};
        for (const auto& entry : shape.history) {
            session.append(entry);
        }
        InMemoryActionLog durable{morph::testing::storageOwner()};
        session.checkpoint(durable, dispatcher);
        auto const out = durable.entries();
        CHECK(describe(out) == shape.forwarded);
        CHECK(morph::journal::replay("AL_Model", out, registry, dispatcher)->into<ALModel>().nickname ==
              shape.nicknameAfterReplay);
    }
}

TEST_CASE("SessionLog::checkpoint: no-op when nothing new since the last checkpoint", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    SessionLog session{morph::testing::storageOwner()};
    session.append(makeEntry("M", "e", "A"));

    InMemoryActionLog durable{morph::testing::storageOwner()};
    session.checkpoint(durable, dispatcher);
    REQUIRE(durable.entries().size() == 1);

    session.checkpoint(durable, dispatcher);  // nothing appended since — must not duplicate
    REQUIRE(durable.entries().size() == 1);
}

TEST_CASE("SessionLog::undoLast: replays the prefix, reconstructing pre-undo state", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    auto session = std::make_shared<SessionLog>(morph::testing::storageOwner());
    auto holder = registry.create("AL_Model");
    holder->attachActionLog(session, "acct-undo");

    auto deposit10 = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 10});
    auto deposit5 = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 5});
    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, deposit10);
    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, deposit5);
    REQUIRE(holder->into<ALModel>().balance == 15);
    REQUIRE(session->entries().size() == 2);

    auto afterUndo1 = session->undoLast("AL_Model", registry, dispatcher);
    REQUIRE(afterUndo1->into<ALModel>().balance == 10);
    REQUIRE(session->entries().size() == 1);

    auto afterUndo2 = session->undoLast("AL_Model", registry, dispatcher);
    REQUIRE(afterUndo2->into<ALModel>().balance == 0);
    REQUIRE(session->entries().empty());

    // Undo on an already-empty log is a no-op that still returns a fresh holder.
    auto afterUndo3 = session->undoLast("AL_Model", registry, dispatcher);
    REQUIRE(afterUndo3->into<ALModel>().balance == 0);
}

TEST_CASE("SessionLog::undoLast: clamps the checkpoint position when undoing past it", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    auto session = std::make_shared<SessionLog>(morph::testing::storageOwner());
    auto holder = registry.create("AL_Model");
    holder->attachActionLog(session, "acct-clamp");

    auto deposit1 = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 1});
    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, deposit1);
    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, deposit1);

    InMemoryActionLog durable{morph::testing::storageOwner()};
    session->checkpoint(durable, dispatcher);  // committedUpTo == 2
    REQUIRE(durable.entries().size() == 2);

    session->undoLast("AL_Model", registry, dispatcher);  // pops entry #2 — committedUpTo must clamp to 1
    REQUIRE(session->entries().size() == 1);

    // A subsequent checkpoint must see nothing pending (checkpoint already
    // covered the one remaining entry before the undo) rather than re-sending it.
    session->checkpoint(durable, dispatcher);
    REQUIRE(durable.entries().size() == 2);
}

// ── Bug B: undoLast after a coalescing checkpoint must not resurrect a
// forwarded entry ────────────────────────────────────────────────────────────
//
// SetNickname coalesces, so a checkpoint over [SetNickname(a), SetNickname(b)]
// forwards a single entry (b). The full-fidelity history still holds two raw
// entries. undoLast pops the raw tail, but a subsequent checkpoint must never
// re-forward the coalesced-away entry `a`: durable state stays monotonic.

TEST_CASE("SessionLog::undoLast: a coalescing checkpoint never re-forwards an undone entry", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALSetNickname>("AL_Model", "AL_SetNickname");

    auto nickA = morph::model::ActionTraits<ALSetNickname>::toJson(ALSetNickname{.name = "a"});
    auto nickB = morph::model::ActionTraits<ALSetNickname>::toJson(ALSetNickname{.name = "b"});

    auto session = std::make_shared<SessionLog>(morph::testing::storageOwner());
    session->append(makeEntry("AL_Model", "acct-b", "AL_SetNickname", nickA, "a"));
    session->append(makeEntry("AL_Model", "acct-b", "AL_SetNickname", nickB, "b"));

    InMemoryActionLog durable{morph::testing::storageOwner()};
    session->checkpoint(durable, dispatcher);  // coalesces [a,b] -> forwards one entry (b)
    REQUIRE(durable.entries().size() == 1);
    REQUIRE(durable.entries()[0].result == "b");

    // undoLast pops the raw tail (b), leaving one raw entry (a) in history.
    session->undoLast("AL_Model", registry, dispatcher);
    REQUIRE(session->entries().size() == 1);

    // The coalescing batch already committed the SetNickname; `a` must NOT be
    // re-forwarded — durable state is forward-only and never regresses.
    session->checkpoint(durable, dispatcher);
    REQUIRE(durable.entries().size() == 1);  // still just the one committed entry
    REQUIRE(durable.entries()[0].result == "b");

    // A genuinely new action appended after the undo must still be forwarded
    // exactly once. This is the case a raw-index watermark gets wrong: the new
    // entry reuses a vector index that a coalesced-away, already-committed entry
    // previously occupied, so an index-based watermark would wrongly skip it (or
    // an over-eager clamp would re-forward the old one). Committed state must be
    // tracked by entry identity, not by position in the mutable history.
    auto nickC = morph::model::ActionTraits<ALSetNickname>::toJson(ALSetNickname{.name = "c"});
    session->append(makeEntry("AL_Model", "acct-b", "AL_SetNickname", nickC, "c"));
    session->checkpoint(durable, dispatcher);

    auto out = durable.entries();
    REQUIRE(out.size() == 2);       // the original committed entry + the new one
    REQUIRE(out[0].result == "b");  // unchanged, never regressed
    REQUIRE(out[1].result == "c");  // the new entry, forwarded exactly once
}

// ── undoLast takes back the last change, not the last attempt ───────────────
//
// A session log records refused attempts as well as applied actions. An undo
// is about state, and a Failed entry never changed any, so the undo has to
// reach past refused attempts to the last Succeeded entry. Each case below is
// one shape of history the outcome field can give the tail.

namespace {
LogEntry depositEntry(int amount, morph::journal::Outcome outcome = morph::journal::Outcome::Succeeded) {
    auto entry = makeEntry("AL_Model", "acct", "AL_Deposit",
                           morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = amount}));
    entry.outcome = outcome;
    if (outcome == morph::journal::Outcome::Failed) {
        entry.error = "refused";
    } else {
        entry.result = std::to_string(amount);
    }
    return entry;
}

std::vector<std::string> payloadsOf(const std::vector<LogEntry>& entries) {
    std::vector<std::string> out;
    out.reserve(entries.size());
    for (const auto& entry : entries) {
        out.push_back(entry.payload + (entry.outcome == morph::journal::Outcome::Failed ? " failed" : ""));
    }
    return out;
}
}  // namespace

TEST_CASE("SessionLog::undoLast: a refused attempt at the tail does not absorb the undo", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    dispatcher.registerAction<ALModel, ALWithdraw>("AL_Model", "AL_Withdraw");

    auto session = std::make_shared<SessionLog>(morph::testing::storageOwner());
    auto holder = registry.create("AL_Model");
    holder->attachActionLog(session, "acct-refused");

    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder,
                        morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 10}));
    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder,
                        morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 5}));
    // A real refusal, so the Failed entry is the one the dispatcher records.
    REQUIRE_THROWS(dispatcher.dispatch("AL_Model", "AL_Withdraw", *holder,
                                       morph::model::ActionTraits<ALWithdraw>::toJson(ALWithdraw{.amount = 999})));
    REQUIRE(session->entries().size() == 3);
    REQUIRE(session->entries()[2].outcome == morph::journal::Outcome::Failed);

    auto undone = session->undoLast("AL_Model", registry, dispatcher);
    CHECK(undone->into<ALModel>().balance == 10);
    // The refusal stays in the history: it happened, and the undo did not take it back.
    auto const remaining = session->entries();
    REQUIRE(remaining.size() == 2);
    CHECK(remaining[0].outcome == morph::journal::Outcome::Succeeded);
    CHECK(remaining[1].actionType == "AL_Withdraw");
    CHECK(remaining[1].outcome == morph::journal::Outcome::Failed);
}

TEST_CASE("SessionLog::undoLast: undoes the last Succeeded entry whatever Failed entries surround it",
          "[action_log][journal]") {
    using morph::journal::Outcome;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    auto const d = [](int amount) { return R"({"amount":)" + std::to_string(amount) + "}"; };
    struct Shape {
        const char* name;
        std::vector<LogEntry> history;
        int balanceAfterUndo;
        std::vector<std::string> historyAfterUndo;
    };
    std::vector<Shape> const shapes{
        {.name = "empty", .history = {}, .balanceAfterUndo = 0, .historyAfterUndo = {}},
        {.name = "only Failed",
         .history = {depositEntry(1, Outcome::Failed), depositEntry(2, Outcome::Failed)},
         .balanceAfterUndo = 0,
         .historyAfterUndo = {d(1) + " failed", d(2) + " failed"}},
        {.name = "Succeeded tail",
         .history = {depositEntry(10), depositEntry(5)},
         .balanceAfterUndo = 10,
         .historyAfterUndo = {d(10)}},
        {.name = "one Failed after the last Succeeded",
         .history = {depositEntry(10), depositEntry(5), depositEntry(7, Outcome::Failed)},
         .balanceAfterUndo = 10,
         .historyAfterUndo = {d(10), d(7) + " failed"}},
        {.name = "several Failed after the last Succeeded",
         .history = {depositEntry(10), depositEntry(5), depositEntry(7, Outcome::Failed),
                     depositEntry(8, Outcome::Failed)},
         .balanceAfterUndo = 10,
         .historyAfterUndo = {d(10), d(7) + " failed", d(8) + " failed"}},
        {.name = "Failed between two Succeeded",
         .history = {depositEntry(10), depositEntry(7, Outcome::Failed), depositEntry(5)},
         .balanceAfterUndo = 10,
         .historyAfterUndo = {d(10), d(7) + " failed"}},
        {.name = "Failed before the only Succeeded",
         .history = {depositEntry(7, Outcome::Failed), depositEntry(5)},
         .balanceAfterUndo = 0,
         .historyAfterUndo = {d(7) + " failed"}},
    };
    for (const auto& shape : shapes) {
        INFO("history: " << shape.name);
        SessionLog session{morph::testing::storageOwner()};
        for (const auto& entry : shape.history) {
            session.append(entry);
        }
        auto undone = session.undoLast("AL_Model", registry, dispatcher);
        CHECK(undone->into<ALModel>().balance == shape.balanceAfterUndo);
        CHECK(payloadsOf(session.entries()) == shape.historyAfterUndo);
    }
}

TEST_CASE("SessionLog::undoLast: repeated undo steps back one applied change at a time past refused attempts",
          "[action_log][journal]") {
    using morph::journal::Outcome;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    SessionLog session{morph::testing::storageOwner()};
    session.append(depositEntry(10));
    session.append(depositEntry(99, Outcome::Failed));
    session.append(depositEntry(5));
    session.append(depositEntry(98, Outcome::Failed));

    CHECK(session.undoLast("AL_Model", registry, dispatcher)->into<ALModel>().balance == 10);
    CHECK(session.undoLast("AL_Model", registry, dispatcher)->into<ALModel>().balance == 0);
    // Nothing applied is left: a further undo changes nothing and removes nothing.
    CHECK(session.undoLast("AL_Model", registry, dispatcher)->into<ALModel>().balance == 0);
    CHECK(session.entries().size() == 2);
}

// ── An undo that cannot finish leaves the history as it found it ─────────────
//
// undoLast's replay can throw at each of its steps: creating the model, the
// payload-schema gate, finding the action, decoding the payload, and running
// it. Whichever step throws, the caller gets no rebuilt model, so nothing was
// undone, and the entry the undo would have dropped must still be in the
// history and still reach the durable sink at the next checkpoint.

TEST_CASE("SessionLog::undoLast: a replay that throws at any step keeps every entry", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    dispatcher.registerAction<ALModel, ALWithdraw>("AL_Model", "AL_Withdraw");

    auto const withSchema = [](LogEntry entry, std::string schema) {
        entry.schema = std::move(schema);
        return entry;
    };
    struct Step {
        const char* name;
        std::string modelType;
        LogEntry first;  // replayed by the undo; the step under test throws on it
    };
    std::vector<Step> const steps{
        {.name = "the model type is unregistered", .modelType = "AL_Model_unregistered", .first = depositEntry(10)},
        {.name = "the payload schema mismatches with no migration",
         .modelType = "AL_Model",
         .first = withSchema(depositEntry(10), "1:0000000000000000")},
        {.name = "the action is unregistered",
         .modelType = "AL_Model",
         .first = makeEntry("AL_Model", "acct", "AL_NoSuchAction", "{}", "0")},
        {.name = "the payload does not decode",
         .modelType = "AL_Model",
         .first = makeEntry("AL_Model", "acct", "AL_Deposit", "not json", "10")},
        {.name = "the re-executed action throws",
         .modelType = "AL_Model",
         .first = makeEntry("AL_Model", "acct", "AL_Withdraw",
                            morph::model::ActionTraits<ALWithdraw>::toJson(ALWithdraw{.amount = 999}), "0")},
    };
    for (const auto& step : steps) {
        INFO("replay throws because " << step.name);
        SessionLog session{morph::testing::storageOwner()};
        session.append(step.first);
        session.append(depositEntry(5));
        session.append(depositEntry(7, morph::journal::Outcome::Failed));
        auto const before = session.entries();
        REQUIRE(before.size() == 3);

        CHECK_THROWS(session.undoLast(step.modelType, registry, dispatcher));

        auto const after = session.entries();
        CHECK(after.size() == before.size());
        for (std::size_t i = 0; i < std::min(after.size(), before.size()); ++i) {
            CHECK(after[i].seq == before[i].seq);
            CHECK(after[i].payload == before[i].payload);
        }
        InMemoryActionLog durable{morph::testing::storageOwner()};
        session.checkpoint(durable, dispatcher);
        CHECK(durable.entries().size() == before.size());
    }
}

TEST_CASE("SessionLog::undoLast: after a failed undo the next undo takes back the same entry",
          "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    SessionLog session{morph::testing::storageOwner()};
    session.append(depositEntry(10));
    session.append(depositEntry(5));

    REQUIRE_THROWS_AS(session.undoLast("AL_Model_unregistered", registry, dispatcher), std::runtime_error);
    CHECK(session.undoLast("AL_Model", registry, dispatcher)->into<ALModel>().balance == 10);
    CHECK(session.entries().size() == 1);
}

// ── Checkpoints asked for from two threads forward in append order ──────────
//
// Two threads ask for a checkpoint of the same SessionLog, interleaved with
// appends from a third. Every one of those runs on the log's owner, one task at
// a time, so entries reach the durable sink in strictly nondecreasing append
// order: each checkpoint's slice is forwarded before the next one starts.

namespace {
/// Durable sink that records the (original, pre-restamp) `seq` of every entry it
/// receives, in the exact order append() is called. Used to assert the forward
/// phase preserves append order under concurrency.
class OrderRecordingSink : public IActionLog {
public:
    void append(LogEntry entry) override {
        std::scoped_lock const lock{_mtx};
        _received.push_back(entry.seq);
    }
    void flush() override {}
    [[nodiscard]] std::vector<LogEntry> entries(std::string_view = {}) const override { return {}; }
    [[nodiscard]] std::vector<uint64_t> received() const {
        std::scoped_lock const lock{_mtx};
        return _received;
    }

private:
    mutable std::mutex _mtx;
    std::vector<uint64_t> _received;
};
}  // namespace

TEST_CASE(
    "SessionLog::checkpoint: checkpoints asked for from two threads forward in strictly nondecreasing append order",
    "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;  // no actions registered -> nothing coalesces
    morph::exec::MainThreadExecutor owner;
    auto session = std::make_shared<SessionLog>(owner);

    constexpr int kEntries = 2000;
    OrderRecordingSink sink;
    std::atomic<bool> go{false};
    std::atomic<int> appended{0};
    std::thread appender{[&] {
        while (!go.load()) { /* spin until every thread is ready */
        }
        for (int i = 0; i < kEntries; ++i) {
            session->append(makeEntry("M", "e", "A"));  // posted: seq runs 1..kEntries in append order
            ++appended;
        }
    }};
    auto checkpointer = [&] {
        while (!go.load()) { /* spin until every thread is ready */
        }
        for (int i = 0; i < 20; ++i) {
            owner.post([&] { session->checkpoint(sink, dispatcher); });
        }
    };
    std::thread t1{checkpointer};
    std::thread t2{checkpointer};
    go.store(true);
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return appended.load() == kEntries; }));
    t1.join();
    t2.join();
    appender.join();
    owner.drain();
    session->checkpoint(sink, dispatcher);  // whatever the last posted checkpoint left behind

    auto got = sink.received();
    REQUIRE(got.size() == static_cast<std::size_t>(kEntries));  // every entry forwarded exactly once
    REQUIRE(std::is_sorted(got.begin(), got.end()));            // and in strictly append order
}

// ── setActionLog / defaultActionLog / ScopedActionLog ───────────────────────
//
// A test binary runs every TEST_CASE in one process, and the default action log
// is process-wide global state — every test here uses ScopedActionLog so its
// override never leaks into a test that runs after it, regardless of order.

TEST_CASE("ScopedActionLog: installs and restores the default action log", "[action_log][default]") {
    REQUIRE(morph::journal::defaultActionLog() == nullptr);
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    {
        morph::journal::ScopedActionLog guard{log};
        REQUIRE(morph::journal::defaultActionLog() == log);
    }
    REQUIRE(morph::journal::defaultActionLog() == nullptr);
}

TEST_CASE("ScopedActionLog: nested scopes restore in the correct order", "[action_log][default]") {
    auto outer = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    auto inner = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    morph::journal::ScopedActionLog outerGuard{outer};
    REQUIRE(morph::journal::defaultActionLog() == outer);
    {
        morph::journal::ScopedActionLog innerGuard{inner};
        REQUIRE(morph::journal::defaultActionLog() == inner);
    }
    REQUIRE(morph::journal::defaultActionLog() == outer);
}

TEST_CASE("ModelFactory::create: auto-attaches the default action log when one is installed",
          "[action_log][default]") {
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    morph::journal::ScopedActionLog guard{log};

    auto holder = morph::model::detail::ModelFactory::create<ALModel>();
    REQUIRE(holder->hasActionLog());

    morph::model::detail::ActionDispatcher dispatcher;
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    auto depositJson = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 12});
    REQUIRE(dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, depositJson) == "12");

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0].entityKey.empty());  // auto-attach uses an empty entityKey
    REQUIRE(entries[0].actionType == "AL_Deposit");
}

TEST_CASE("ModelFactory::create: does not attach a log when no default is installed", "[action_log][default]") {
    REQUIRE(morph::journal::defaultActionLog() == nullptr);
    auto holder = morph::model::detail::ModelFactory::create<ALModel>();
    REQUIRE_FALSE(holder->hasActionLog());
}

TEST_CASE("IModelHolder::attachActionLog: an explicit call overrides the auto-attached default",
          "[action_log][default]") {
    auto defaultLog = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    morph::journal::ScopedActionLog guard{defaultLog};

    auto holder = morph::model::detail::ModelFactory::create<ALModel>();  // auto-attaches defaultLog
    auto specificLog = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    holder->attachActionLog(specificLog, "acct-override");  // explicit call wins

    morph::model::detail::ActionDispatcher dispatcher;
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    auto depositJson = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 3});
    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, depositJson);

    REQUIRE(defaultLog->entries().empty());
    auto entries = specificLog->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0].entityKey == "acct-override");
}

TEST_CASE("ModelFactory::create: auto-attach also reaches server-created holders (ModelRegistryFactory)",
          "[action_log][default]") {
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    morph::journal::ScopedActionLog guard{log};

    // ModelRegistryFactory::registerModel<Model> is exactly what RemoteServer
    // uses to construct instances for every remote/simulated-remote client —
    // it routes through the same ModelFactory::create<Model>(), so the global
    // default reaches server-side instances with no contextKey/LogProvider
    // wiring needed.
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    auto holder = registry.create("AL_Model");
    REQUIRE(holder->hasActionLog());
    auto depositJson = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 7});
    dispatcher.dispatch("AL_Model", "AL_Deposit", *holder, depositJson);

    REQUIRE(log->entries().size() == 1);
}

// ── LogEntry::causalParentId ─────────────────────────────────────────────────

TEST_CASE("LogEntry::causalParentId defaults to empty and round-trips through toJson/fromJson",
          "[action_log][causal]") {
    LogEntry entry = makeEntry("AL_Model", "acct-1", "AL_Deposit");
    REQUIRE(entry.causalParentId.empty());  // sentinel for "no parent", mirroring idempotencyKey's empty default

    entry.causalParentId = "cause-123";
    const auto json = morph::journal::toJson(entry);
    const auto decoded = morph::journal::fromJson(json);
    REQUIRE(decoded.causalParentId == "cause-123");
}

TEST_CASE("LogEntry::causalParentId is additive: a legacy line missing the key decodes with the empty default",
          "[action_log][causal]") {
    // A pre-existing on-disk line written before causalParentId existed has no
    // such key -- fromJson's leniency (error_on_unknown_keys = false plus every
    // absent key falling back to its member default) must still decode it, the
    // same guarantee `v`/`idempotencyKey` already document.
    const std::string legacyLine =
        R"({"seq":1,"modelType":"AL_Model","entityKey":"","actionType":"AL_Deposit","payload":"{}","result":"7",)"
        R"("outcome":"Succeeded","error":"","principal":"","timestampMs":123})";
    const auto decoded = morph::journal::fromJson(legacyLine);
    REQUIRE(decoded.causalParentId.empty());
}

// ── morph::journal::isReplaying() ────────────────────────────────────────────

TEST_CASE("journal::isReplaying: false outside of replay()", "[action_log][journal][replay-mode]") {
    REQUIRE_FALSE(morph::journal::isReplaying());
}

TEST_CASE("journal::isReplaying: true for every dispatch inside replay(), false again afterward",
          "[action_log][journal][replay-mode]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");

    // ALModel::execute doesn't itself observe isReplaying() -- this test only
    // confirms replay() doesn't leave the flag stuck on afterward. The next
    // test case (RMModel) confirms the flag is actually true from inside a
    // replayed Model::execute.
    REQUIRE_FALSE(morph::journal::isReplaying());

    std::vector<LogEntry> entries{
        makeEntry("AL_Model", "", "AL_Deposit",
                  morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 10})),
    };
    auto holder = morph::journal::replay("AL_Model", entries, registry, dispatcher);
    REQUIRE(holder->into<ALModel>().balance == 10);

    REQUIRE_FALSE(morph::journal::isReplaying());  // flag is scoped to replay()'s own call, not left set
}

TEST_CASE("journal::isReplaying: observable as true from inside a replayed Model::execute",
          "[action_log][journal][replay-mode]") {
    // A model that reads morph::journal::isReplaying() from inside execute()
    // (the shape Phase 6's rules engine will use to suppress rule evaluation)
    // must see true while replay() is dispatching, and false for an ordinary
    // (non-replayed) call.
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<RMModel>("RM_Model");
    dispatcher.registerAction<RMModel, ALDeposit>("RM_Model", "AL_Deposit");

    // Ordinary (non-replayed) dispatch: isReplaying() must read false.
    {
        auto holder = registry.create("RM_Model");
        auto depositJson = morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 3});
        dispatcher.dispatch("RM_Model", "AL_Deposit", *holder, depositJson);
        REQUIRE_FALSE(holder->into<RMModel>().sawReplayingDuringExecute);
    }

    // Replayed dispatch: isReplaying() must read true from inside execute().
    {
        std::vector<LogEntry> entries{makeEntry(
            "RM_Model", "", "AL_Deposit", morph::model::ActionTraits<ALDeposit>::toJson(ALDeposit{.amount = 3}))};
        auto holder = morph::journal::replay("RM_Model", entries, registry, dispatcher);
        REQUIRE(holder->into<RMModel>().sawReplayingDuringExecute);
    }
}

// Mutation: check the procedure entry only while replaying (it is taken out first, so the undo reports success).
TEST_CASE("SessionLog::undoLast: a procedure's entry at the end is refused and stays", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALDeposit>("AL_Model", "AL_Deposit");
    SessionLog session{morph::testing::storageOwner()};
    session.append(makeEntry("AL_Model", "acct-1", "AL_Deposit", R"({"amount":10})", "10"));
    session.append(makeEntry(std::string{morph::procedure::detail::kProceduresTypeId}, "", "Transfer", "{}", "1"));
    CHECK_THROWS_AS(session.undoLast("AL_Model", registry, dispatcher), std::runtime_error);
    CHECK(session.entries().size() == 2);
}

namespace {

// A model whose result depends on the key it was attached with.
struct ALKeyedModel {
    std::string key;
    std::string seen;
    void attachIdentity(std::string primary) { key = std::move(primary); }
    int execute(const ALDeposit& a) {
        seen += key + ":" + std::to_string(a.amount) + " ";
        return a.amount;
    }
};

}  // namespace

template <>
struct morph::model::ModelTraits<ALKeyedModel> {
    static constexpr std::string_view typeId() { return "AL_KeyedModel"; }
};

// Mutation: create the holder without the key (the actions run as those of an instance that has none).
TEST_CASE("journal::replay and SessionLog::undoLast rebuild a keyed model with its key", "[action_log][journal]") {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALKeyedModel>("AL_KeyedModel");
    dispatcher.registerAction<ALKeyedModel, ALDeposit>("AL_KeyedModel", "AL_Deposit");
    SessionLog session{morph::testing::storageOwner()};
    session.append(makeEntry("AL_KeyedModel", "acct-7", "AL_Deposit", R"({"amount":1})", "1"));
    session.append(makeEntry("AL_KeyedModel", "acct-7", "AL_Deposit", R"({"amount":2})", "2"));
    auto const whole = morph::journal::replay("AL_KeyedModel", session.entries(), registry, dispatcher,
                                              morph::journal::defaultPayloadMigrations(),
                                              morph::journal::UnstampedPayloadPolicy::Replay, "acct-7");
    CHECK(whole->into<ALKeyedModel>().seen == "acct-7:1 acct-7:2 ");
    auto const undone = session.undoLast("AL_KeyedModel", registry, dispatcher, "acct-7");
    CHECK(undone->into<ALKeyedModel>().seen == "acct-7:1 ");
}

// Mutation: let the append's failure out of the handler for the rejection (the caller reads "journal is full").
TEST_CASE("a rejected action whose entry the log refuses still fails with the model's own error",
          "[action_log][dispatch]") {
    class FullLog final : public IActionLog {
    public:
        void append(LogEntry /*entry*/) override { throw std::runtime_error("journal is full"); }
        void flush() override {}
        [[nodiscard]] std::vector<LogEntry> entries(std::string_view /*entityKey*/) const override { return {}; }
    };
    morph::log::ScopedLoggerOverride const quiet{[](morph::log::LogLevel, std::string_view) {}};
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    registry.registerModel<ALModel>("AL_Model");
    dispatcher.registerAction<ALModel, ALWithdraw>("AL_Model", "AL_Withdraw");
    auto holder = registry.create("AL_Model");
    holder->attachActionLog(std::make_shared<FullLog>(), "acct");
    auto const seen =
        reportedFromCall([&] { dispatcher.dispatch("AL_Model", "AL_Withdraw", *holder, R"({"amount":50})"); });
    CHECK_FALSE(seen.recordingError);
    CHECK(seen.what == "insufficient funds");
}
