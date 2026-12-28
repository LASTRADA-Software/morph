// SPDX-License-Identifier: Apache-2.0
//
// The runner of a backend's jobs (docs/spec/core/jobs.md), driven from one thread with an injected clock. A test that
// needs no server of its own runs on `LocalBackend` and on `RemoteServer`.

#include <algorithm>
#include <atomic>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <core/async/AsyncQueue.hpp>
#include <core/async/Cancellation.hpp>
#include <core/async/Task.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/procedure.hpp>
#include <morph/core/remote.hpp>
#include <morph/jobs/job.hpp>
#include <morph/jobs/job_store.hpp>
#include <morph/jobs/jobs_config.hpp>
#include <morph/jobs/jobs_control.hpp>
#include <morph/journal/journal.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "test_support.hpp"

using namespace std::chrono_literals;
using morph::jobs::IJobStore;
using morph::jobs::JobOptions;
using morph::jobs::JobRecord;
using morph::jobs::JobsConfig;
using morph::jobs::JobState;
using morph::jobs::Lane;
using morph::jobs::MemoryJobStore;
using morph::jobs::prepare;
using morph::jobs::Repeat;
using morph::jobs::Requested;
using morph::testing::StepExecutor;
using morph::testing::waitUntil;
using morph::time::DateTime;

// File-scope, not anonymous-namespaced: glaze's reflection of an action needs a type with linkage.
// NOLINTBEGIN(misc-use-internal-linkage)
struct RunnerCursor {
    std::int64_t after = 0;
    std::string pad;
};
struct RunnerDone {
    std::int64_t rows = 0;
    std::string pad;
};
/// Repeatable, stepped, and the same without `repeat`.
struct RunnerSafe {
    std::string name;
    std::int64_t steps = 1;
    std::optional<RunnerCursor> resume;
};
struct RunnerOnce {
    std::string name;
    std::int64_t steps = 1;
    std::optional<RunnerCursor> resume;
};
/// One step, in a lane of its action.
struct RunnerLane {
    std::string name;
    std::int64_t steps = 1;
    std::optional<RunnerCursor> resume;
};
/// Task handlers that wait for their queue in `World::queues`.
struct RunnerWaitSafe {
    std::string name;
};
struct RunnerWaitOnce {
    std::string name;
};
/// On a shared instance.
struct RunnerKeyed {
    std::string account;
    std::int64_t steps = 1;
    std::optional<RunnerCursor> resume;
};
struct RunnerAsk {
    std::string account;
};
struct RunnerTransfer {
    int amount = 0;
};
/// Not repeatable, for the test on several threads.
struct RunnerCounted {
    std::int64_t steps = 1;
    std::optional<RunnerCursor> resume;
};
/// What `RunnerSafe` changes.
struct RunnerEntry {
    std::int64_t id = 0;
};
/// Only a positive amount validates.
struct RunnerChecked {
    int amount = 0;
    [[nodiscard]] bool validate() const { return amount > 0; }
};
// NOLINTEND(misc-use-internal-linkage)

namespace {

using RunnerStep = morph::jobs::Step<RunnerDone, RunnerCursor>;

/// One call of an action, as the model saw it.
struct Call {
    std::string name;
    std::int64_t after = 0;
    std::string stepKey;
    morph::session::Context session;
    std::string originKind;
    void const* model = nullptr;
};

/// What the actions do and what they saw. One thread runs everything.
struct World {
    std::vector<Call> calls;
    /// Called in each step, before it returns; may throw.
    std::function<void(Call const&)> during;
    /// Replaces the step's result.
    std::function<std::optional<RunnerStep>(Call const&)> answer;
    /// What each job's Task handler waits for, by the job's name.
    std::map<std::string, std::unique_ptr<core::async::AsyncQueue<int>>> queues;
    /// How many Task handlers were stopped.
    int stopped = 0;
};

World& world() {
    static World instance;
    return instance;
}

std::atomic<std::int64_t>& countedSteps() {
    static std::atomic<std::int64_t> steps{0};
    return steps;
}

Call const& note(std::string const& name, std::int64_t after, void const* model) {
    auto const* session = morph::session::current();
    auto const* origin = morph::session::currentOrigin();
    world().calls.push_back(Call{.name = name,
                                 .after = after,
                                 .stepKey = std::string{morph::jobs::stepKey()},
                                 .session = session != nullptr ? *session : morph::session::Context{},
                                 .originKind = origin != nullptr ? origin->kind : std::string{},
                                 .model = model});
    if (world().during) {
        auto const call = world().calls.back();
        world().during(call);
    }
    return world().calls.back();
}

template <typename Action>
RunnerStep takeStep(std::string const& name, Action const& action, void const* model) {
    std::int64_t const after = action.resume ? action.resume->after : 0;
    Call const call = note(name, after, model);
    if (world().answer) {
        if (auto step = world().answer(call)) {
            return std::move(*step);
        }
    }
    if (after + 1 < action.steps) {
        return {.next = RunnerCursor{.after = after + 1}, .progress = {.done = after + 1, .total = action.steps}};
    }
    return {.result = RunnerDone{.rows = after + 1}, .progress = {.done = after + 1, .total = action.steps}};
}

core::async::Task<RunnerDone> waitForQueue(std::string name, void const* model) {
    note(name, 0, model);
    std::optional<int> item;
    try {
        item = co_await world().queues.at(name)->pop();
    } catch (core::async::OperationCancelled const&) {
        world().stopped += 1;
        throw;
    }
    if (!item) {
        world().stopped += 1;
        throw core::async::OperationCancelled{};
    }
    co_return RunnerDone{.rows = *item};
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage,readability-convert-member-functions-to-static)
struct RunnerModel {
    RunnerStep execute(RunnerSafe const& action) { return takeStep(action.name, action, this); }
    RunnerStep execute(RunnerOnce const& action) { return takeStep(action.name, action, this); }
    RunnerStep execute(RunnerLane const& action) { return takeStep(action.name, action, this); }
    core::async::Task<RunnerDone> execute(RunnerWaitSafe action) { return waitForQueue(std::move(action.name), this); }
    core::async::Task<RunnerDone> execute(RunnerWaitOnce action) { return waitForQueue(std::move(action.name), this); }
    RunnerStep execute(RunnerCounted const& action) {
        countedSteps().fetch_add(1);
        std::int64_t const done = (action.resume ? action.resume->after : 0) + 1;
        return done < action.steps ? RunnerStep{.next = RunnerCursor{.after = done}}
                                   : RunnerStep{.result = RunnerDone{.rows = done}};
    }
    RunnerDone execute(RunnerChecked const& action) {
        note("checked", action.amount, this);
        return {};
    }
};
struct RunnerAccount {
    RunnerStep execute(RunnerKeyed const& action) { return takeStep(action.account, action, this); }
    RunnerDone execute(RunnerAsk const& action) {
        note("ask " + action.account, 0, this);
        return {};
    }
};
// NOLINTEND(misc-use-internal-linkage,readability-convert-member-functions-to-static)

template <>
struct morph::model::ModelFacts<RunnerModel> {
    static constexpr bool stateless = true;
};
template <>
struct morph::model::ModelKeyTraits<RunnerAccount> {
    using PrimaryKey = std::string;
};
BRIDGE_KEY_FROM(RunnerKeyed, &RunnerKeyed::account);
BRIDGE_KEY_FROM(RunnerAsk, &RunnerAsk::account);

namespace {
// A procedure's parameters live in its host's frame until it has settled.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters)
core::async::Task<RunnerDone> runTransfer(RunnerTransfer const& action, morph::procedure::ProcedureContext&) {
    note("transfer", action.amount, nullptr);
    co_return RunnerDone{.rows = action.amount};
}

constexpr Repeat kRepeat{.attempts = 3, .first = 10s, .most = 15s};
}  // namespace

BRIDGE_REGISTER_MODEL(RunnerModel, "Runner_Model")
BRIDGE_REGISTER_ACTION(RunnerModel, RunnerSafe, "Runner_Safe")
BRIDGE_REGISTER_ACTION(RunnerModel, RunnerOnce, "Runner_Once")
BRIDGE_REGISTER_ACTION(RunnerModel, RunnerLane, "Runner_Lane")
BRIDGE_REGISTER_ACTION(RunnerModel, RunnerWaitSafe, "Runner_WaitSafe")
BRIDGE_REGISTER_ACTION(RunnerModel, RunnerWaitOnce, "Runner_WaitOnce")
BRIDGE_REGISTER_ACTION(RunnerModel, RunnerChecked, "Runner_Checked")
BRIDGE_REGISTER_ACTION(RunnerModel, RunnerCounted, "Runner_Counted")
BRIDGE_REGISTER_RECORD(RunnerEntry, "Runner_Entry")
BRIDGE_REGISTER_EFFECTS(RunnerSafe, morph::effects::changes<RunnerEntry>)
BRIDGE_REGISTER_MODEL(RunnerAccount, "Runner_Account")
BRIDGE_REGISTER_ACTION(RunnerAccount, RunnerKeyed, "Runner_Keyed")
BRIDGE_REGISTER_ACTION(RunnerAccount, RunnerAsk, "Runner_Ask")
BRIDGE_REGISTER_PROCEDURE(RunnerTransfer, runTransfer, "Runner_Transfer")

BRIDGE_REGISTER_JOB(RunnerModel, RunnerSafe, (JobOptions{.repeat = kRepeat, .keepFor = 1h}))
BRIDGE_REGISTER_JOB(RunnerModel, RunnerOnce)
BRIDGE_REGISTER_JOB(RunnerModel, RunnerCounted)
BRIDGE_REGISTER_JOB(RunnerModel, RunnerLane, (JobOptions{.lane = Lane::PerAction, .repeat = kRepeat}))
BRIDGE_REGISTER_JOB(RunnerModel, RunnerWaitSafe, (JobOptions{.repeat = kRepeat, .stepTimeout = 200ms}))
BRIDGE_REGISTER_JOB(RunnerModel, RunnerWaitOnce, (JobOptions{.stepTimeout = 200ms}))
BRIDGE_REGISTER_JOB(RunnerModel, RunnerChecked, (JobOptions{.repeat = kRepeat}))
BRIDGE_REGISTER_JOB(RunnerAccount, RunnerKeyed,
                    (JobOptions{.repeat = Repeat{.attempts = 100, .first = 1ms, .most = 24h}}))
BRIDGE_REGISTER_JOB(morph::procedure::Procedures, RunnerTransfer)

namespace {

/// A process's view of the rows, which outlive it: `cut()` is the process ending.
class ProcessStore final : public IJobStore {
public:
    explicit ProcessStore(std::shared_ptr<MemoryJobStore> rows) : _rows{std::move(rows)} {}

    /// Called before each write and read; a throw is the store's.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): the test sets it.
    std::function<void(std::string_view call, JobRecord const* row)> before;
    /// Ends the process: nothing it still does reaches the rows.
    void cut() { _cut = true; }

    std::string insert(JobRecord const& job) override {
        check("insert", &job);
        return _rows->insert(job);
    }
    [[nodiscard]] std::optional<JobRecord> find(std::string_view jobId) override {
        check("find", nullptr);
        return _rows->find(jobId);
    }
    void save(JobRecord const& job) override {
        check("save", &job);
        _rows->save(job);
    }
    [[nodiscard]] std::vector<JobRecord> due(DateTime now, std::span<std::string const> running,
                                             std::size_t limit) override {
        check("due", nullptr);
        return _rows->due(now, running, limit);
    }
    [[nodiscard]] std::optional<DateTime> nextReady(DateTime now) override {
        check("nextReady", nullptr);
        return _rows->nextReady(now);
    }
    [[nodiscard]] std::vector<JobRecord> list(morph::jobs::JobQuery const& query) override {
        check("list", nullptr);
        return _rows->list(query);
    }
    [[nodiscard]] std::size_t count(morph::jobs::JobQuery const& query) override {
        check("count", nullptr);
        return _rows->count(query);
    }
    void remove(std::string_view jobId) override {
        check("remove", nullptr);
        _rows->remove(jobId);
    }
    [[nodiscard]] std::vector<morph::jobs::ScheduleState> schedules() override { return _rows->schedules(); }
    void saveSchedule(morph::jobs::ScheduleState const& state) override { _rows->saveSchedule(state); }

private:
    void check(std::string_view call, JobRecord const* row) const {
        if (_cut) {
            throw std::runtime_error{"the process has ended"};
        }
        if (before) {
            before(call, row);
        }
    }

    std::shared_ptr<MemoryJobStore> _rows;
    bool _cut = false;
};

struct Local {
    static constexpr bool remote = false;
};
struct Remote {
    static constexpr bool remote = true;
};

/// Refuses the actions named in `refused`.
struct RightsAuthorizer final : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }
    [[nodiscard]] bool authorizeJob(morph::session::Context const& ctx, std::string_view modelType,
                                    std::string_view actionType) const override {
        asked.push_back(ctx);
        lastPair = std::string{modelType} + "/" + std::string{actionType};
        return allow;
    }
    [[nodiscard]] bool authorizeInstance(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                         std::string_view /*actionType*/, std::uint64_t /*modelId*/,
                                         std::string_view /*ownerPrincipal*/) const override {
        return allowInstance;
    }
    mutable std::vector<morph::session::Context> asked;
    mutable std::string lastPair;
    bool allow = true;
    bool allowInstance = true;
};

/// The rows and the clock, which every process of a test shares.
struct Rig {
    Rig() { world() = World{}; }
    ~Rig() { world() = World{}; }
    Rig(Rig const&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig&&) = delete;

    DateTime now = DateTime{std::chrono::sys_days{std::chrono::year{2027} / 3 / 1} + 8h};
    morph::time::ScopedNowOverride clock{[this] { return now; }};
    std::shared_ptr<MemoryJobStore> rows = std::make_shared<MemoryJobStore>();

    template <typename Model = RunnerModel, typename Action>
    std::string queue(Action const& action, std::string const& principal = "ada") {
        // One millisecond apart, so that jobs run in the order they are queued.
        now = DateTime{now.value + 1ms};
        return rows->insert(prepare<Model>(action, {.principal = principal}));
    }
    [[nodiscard]] JobRecord row(std::string const& jobId) const {
        auto found = rows->find(jobId);
        REQUIRE(found);
        return *found;
    }
    void pass(std::chrono::milliseconds time) { now = DateTime{now.value + time}; }
};

/// One process: a backend with its jobs, on one thread.
template <typename Backend>
struct Process {
    explicit Process(Rig& rig, std::function<void(JobsConfig&, morph::backend::ServerConfig&)> const& change = {})
        : store{std::make_shared<ProcessStore>(rig.rows)} {
        morph::backend::ServerConfig config;
        JobsConfig jobs{.store = store, .pollInterval = 60s, .shutdownGrace = 0ms};
        if (change) {
            change(jobs, config);
        }
        if constexpr (Backend::remote) {
            config.clock = [&rig] { return rig.now; };
            config.jobs = jobs;
            server = std::make_shared<morph::backend::RemoteServer>(pool, authorizer, config);
        } else {
            auto backend = std::make_unique<morph::backend::LocalBackend>(pool);
            local = backend.get();
            bridge = std::make_unique<morph::bridge::Bridge>(std::move(backend), pool);
            local->setJobs(jobs, [&rig] { return rig.now; });
        }
    }
    // NOLINTNEXTLINE(bugprone-exception-escape): a throw while a test's process ends is a failure of the test program.
    ~Process() { end(); }
    Process(Process const&) = delete;
    Process& operator=(Process const&) = delete;
    Process(Process&&) = delete;
    Process& operator=(Process&&) = delete;

    /// Looks for work and runs until nothing is left to do now.
    void run() {
        wake();
        pool.runAll();
    }
    void wake() const {
        if constexpr (Backend::remote) {
            server->wakeJobs();
        } else {
            local->wakeJobs();
        }
    }
    /// Runs until @p done, one task at a time.
    void runTo(std::function<bool()> const& done) {
        wake();
        while (!done()) {
            REQUIRE(pool.runOne());
        }
    }
    static void give(std::string const& name) { static_cast<void>(world().queues.at(name)->push(1)); }
    /// The process ends at once; what it had not stored is lost.
    void crash() {
        store->cut();
        end();
    }
    void end() {
        if constexpr (Backend::remote) {
            if (server) {
                server->beginShutdown();
                server->stopTimers();
                pool.runAll();
                server.reset();
            }
        } else {
            bridge.reset();
        }
        pool.runAll();
    }
    /// Gives the waiting Task handlers something to wait on.
    void park() {
        for (auto const* name : {"a", "b"}) {
            world().queues[name] =
                std::make_unique<core::async::AsyncQueue<int>>(pool.coreExecutor(), core::async::AsyncQueueOptions{});
        }
    }
    [[nodiscard]] morph::jobs::JobsControl jobs() const {
        if constexpr (Backend::remote) {
            return server->jobs();
        } else {
            return local->jobs();
        }
    }

    using Verb = void (morph::jobs::JobsControl::*)(std::string, morph::jobs::JobsControl::Answer) const;
    /// Asks; the answer is added to `answers`: empty when it was accepted, else the refusal's code.
    void post(Verb verb, std::string const& jobId) {
        (jobs().*verb)(jobId, [this](std::expected<JobRecord, std::exception_ptr> job) {
            if (job) {
                last = std::move(*job);
                answers.emplace_back();
                return;
            }
            try {
                std::rethrow_exception(job.error());
            } catch (morph::model::ActionRefusal const& refusal) {
                answers.push_back(refusal.code());
            } catch (std::exception const& error) {
                answers.emplace_back(error.what());
            }
        });
    }
    /// Asks and runs until the answer.
    std::string ask(Verb verb, std::string const& jobId) {
        auto const before = answers.size();
        post(verb, jobId);
        while (answers.size() == before) {
            REQUIRE(pool.runOne());
        }
        return answers.back();
    }
    /// Asks from inside the job's `call`th step, so that the runner is asked before it learns how the step ended.
    void askDuring(std::size_t call, std::vector<Verb> verbs, std::string const& jobId) {
        world().during = [this, call, verbs = std::move(verbs), jobId](Call const&) {
            if (world().calls.size() == call) {
                for (auto const verb : verbs) {
                    post(verb, jobId);
                }
            }
        };
    }

    std::vector<std::string> answers;
    JobRecord last;

    StepExecutor pool;
    std::shared_ptr<ProcessStore> store;
    std::shared_ptr<RightsAuthorizer> authorizer = std::make_shared<RightsAuthorizer>();
    std::shared_ptr<morph::backend::RemoteServer> server;
    std::unique_ptr<morph::bridge::Bridge> bridge;
    morph::backend::LocalBackend* local = nullptr;
};

using Control = morph::jobs::JobsControl;

std::vector<std::string> names() {
    std::vector<std::string> out;
    for (auto const& call : world().calls) {
        out.push_back(call.name + std::to_string(call.after));
    }
    return out;
}

std::string codeOf(JobRecord const& row) { return row.error ? row.error->code : std::string{}; }

using Names = std::vector<std::string>;

}  // namespace

TEMPLATE_TEST_CASE("jobs runner: a stepped job runs to its result", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 3});
    Process<TestType> process{rig};
    process.run();

    CHECK(names() == Names{"a0", "a1", "a2"});
    auto const row = rig.row(job);
    CHECK(row.state == JobState::Succeeded);
    CHECK(row.result == R"({"rows":3,"pad":""})");
    CHECK(row.progress.done == 3);
    CHECK(row.progress.total == 3);
    CHECK(row.step == 3);
    CHECK(row.startedAt == rig.now);
    CHECK(row.finishedAt == rig.now);
    // `keepFor` of the action.
    CHECK(row.expiresAt == DateTime{rig.now.value + 1h});
}

TEMPLATE_TEST_CASE("jobs runner: a step sees the job's principal, its key and no token", "[jobs][runner]", Local,
                   Remote) {
    Rig rig;
    auto record = prepare<RunnerModel>(RunnerSafe{.name = "a", .steps = 2}, {.principal = "ada", .locale = "de"});
    record.metadata["tenant"] = "north";
    auto const job = rig.rows->insert(record);
    Process<TestType> process{rig};
    process.run();

    REQUIRE(world().calls.size() == 2);
    auto const& first = world().calls.front();
    CHECK(first.session.principal == "ada");
    CHECK(first.session.locale == "de");
    CHECK(first.session.metadata.at("tenant") == "north");
    CHECK(first.session.token.empty());
    CHECK(first.session.requestId == job + "#1");
    CHECK(first.originKind == "job");
    CHECK(first.stepKey == job + "#1");
    CHECK(world().calls.back().stepKey == job + "#2");
    // Outside a step there is no key.
    CHECK(morph::jobs::stepKey().empty());
}

TEMPLATE_TEST_CASE("jobs runner: a procedure is a job of one step", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue<morph::procedure::Procedures>(RunnerTransfer{.amount = 7});
    Process<TestType> process{rig};
    process.run();
    CHECK(names() == Names{"transfer7"});
    CHECK(rig.row(job).state == JobState::Succeeded);
    CHECK(rig.row(job).result == R"({"rows":7,"pad":""})");
}

TEMPLATE_TEST_CASE("jobs runner: the steps of a keyed model share its live instance, and hold nothing between them",
                   "[jobs][runner]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig};
    std::uint64_t instance = 0;
    // NOLINTNEXTLINE(misc-const-correctness): the local backend's branch fills it.
    std::optional<morph::bridge::BridgeHandler<RunnerAccount, morph::bridge::AllowShared>> handler;
    if constexpr (TestType::remote) {
        process.server->handle(morph::wire::encode(morph::wire::makeAttach("Runner_Account", "acme")),
                               [&](std::string const& text) { instance = morph::wire::decode(text).modelId; });
    } else {
        handler.emplace(*process.bridge, &process.pool);
        handler->execute(RunnerAsk{.account = "acme"}).then([](RunnerDone const&) {}).onError([](auto const&) {});
    }
    // An action sent during the first step runs before the second one.
    world().during = [&](Call const& call) {
        if (call.name != "acme" || call.after != 0) {
            return;
        }
        if constexpr (TestType::remote) {
            morph::wire::Envelope env;
            env.kind = "execute";
            env.modelType = "Runner_Account";
            env.actionType = "Runner_Ask";
            env.modelId = instance;
            env.body = R"({"account":"acme"})";
            process.server->handle(morph::wire::encode(env), [](std::string const&) {});
        } else {
            handler->execute(RunnerAsk{.account = "acme"}).then([](RunnerDone const&) {}).onError([](auto const&) {});
        }
    };
    if constexpr (TestType::remote) {
        process.pool.runAll();
        REQUIRE(instance != 0);
    }
    process.pool.runAll();
    auto const job = rig.queue<RunnerAccount>(RunnerKeyed{.account = "acme", .steps = 2});
    process.run();
    CHECK(rig.row(job).state == JobState::Succeeded);
    auto const seen = names();
    auto const firstStep = std::ranges::find(seen, "acme0");
    auto const asked = std::find(firstStep, seen.end(), "ask acme0");
    auto const secondStep = std::ranges::find(seen, "acme1");
    REQUIRE(secondStep != seen.end());
    CHECK(asked < secondStep);
    // One instance served them all.
    CHECK(std::ranges::all_of(world().calls, [](Call const& call) { return call.model == world().calls[0].model; }));
}

TEMPLATE_TEST_CASE("jobs runner: a restart goes on at the interrupted step", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 3});
    {
        // The second step has run and its outcome is never stored.
        Process<TestType> process{rig};
        process.runTo([] { return world().calls.size() == 2; });
        process.crash();
    }
    CHECK(rig.row(job).state == JobState::Running);
    Process<TestType> process{rig};
    process.run();
    CHECK(names() == Names{"a0", "a1", "a1", "a2"});
    // The key of the repeated step is the same.
    CHECK(world().calls[1].stepKey == world().calls[2].stepKey);
    CHECK(rig.row(job).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs runner: an interrupted step that is not repeatable is not run again", "[jobs][runner]", Local,
                   Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerOnce{.name = "a", .steps = 3});
    {
        Process<TestType> process{rig};
        process.runTo([] { return world().calls.size() == 2; });
        process.crash();
    }
    {
        Process<TestType> process{rig};
        process.run();
    }
    CHECK(names() == Names{"a0", "a1"});
    auto const row = rig.row(job);
    CHECK(row.state == JobState::Failed);
    CHECK(codeOf(row) == "morph.jobs.interrupted");
    CHECK(row.mayHaveRun);

    // Repeated by hand, it goes on from that step.
    Process<TestType> process{rig};
    CHECK(process.ask(&Control::retry, job).empty());
    process.run();
    CHECK(names() == Names{"a0", "a1", "a1", "a2"});
    CHECK(rig.row(job).state == JobState::Succeeded);
    CHECK_FALSE(rig.row(job).mayHaveRun);
}

TEMPLATE_TEST_CASE("jobs runner: a job that is not repeatable goes on when the process ended between two steps",
                   "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerOnce{.name = "a", .steps = 2});
    {
        Process<TestType> process{rig};
        process.runTo([&] { return rig.row(job).step == 2 && rig.row(job).attempt == 0; });
        process.crash();
    }
    Process<TestType> process{rig};
    process.run();
    CHECK(names() == Names{"a0", "a1"});
    CHECK(rig.row(job).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs runner: a step that ends the process is given up after its attempts", "[jobs][runner]", Local,
                   Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a"});
    for (std::size_t attempt = 1; attempt <= 3; ++attempt) {
        Process<TestType> process{rig};
        process.runTo([attempt] { return world().calls.size() == attempt; });
        process.crash();
    }
    Process<TestType> process{rig};
    process.run();
    CHECK(world().calls.size() == 3);
    CHECK(rig.row(job).state == JobState::Failed);
    CHECK(codeOf(rig.row(job)) == "morph.jobs.interrupted");
    CHECK_FALSE(rig.row(job).mayHaveRun);
}

TEMPLATE_TEST_CASE("jobs runner: a repeatable step that throws is tried again after its waits", "[jobs][runner]",
                   Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 2});
    world().during = [](Call const& call) {
        if (call.after == 1) {
            throw std::runtime_error{"disk full"};
        }
    };
    Process<TestType> process{rig};
    process.run();
    REQUIRE(names() == Names{"a0", "a1"});
    CHECK(rig.row(job).state == JobState::Running);
    CHECK(rig.row(job).attempt == 1);
    CHECK(rig.row(job).readyAt == DateTime{rig.now.value + 10s});

    rig.pass(9'999ms);
    process.run();
    CHECK(world().calls.size() == 2);
    rig.pass(1ms);
    process.run();
    CHECK(world().calls.size() == 3);
    // Twice the first wait, but at most `most`.
    CHECK(rig.row(job).readyAt == DateTime{rig.now.value + 15s});
    rig.pass(15s);

    SECTION("and fails after the last attempt, with its cursor and progress") {
        process.run();
        auto const row = rig.row(job);
        CHECK(world().calls.size() == 4);
        CHECK(row.state == JobState::Failed);
        REQUIRE(row.error);
        CHECK(row.error->code.empty());
        // A server's client is told a reference; the text stays in its log.
        CHECK(row.error->message.contains("disk full") != TestType::remote);
        CHECK_FALSE(row.mayHaveRun);
        CHECK(row.progress.done == 1);

        world().during = nullptr;
        CHECK(process.ask(&Control::retry, job).empty());
        process.run();
        CHECK(names().back() == "a1");
        CHECK(rig.row(job).state == JobState::Succeeded);
        CHECK_FALSE(rig.row(job).error);
    }
    SECTION("and goes on when it succeeds, with its attempts counted anew") {
        world().during = nullptr;
        process.run();
        CHECK(rig.row(job).state == JobState::Succeeded);
        CHECK(rig.row(job).attempt == 0);
        CHECK_FALSE(rig.row(job).error);
    }
}

TEMPLATE_TEST_CASE("jobs runner: a wait doubled 98 times is the longest one", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue<RunnerAccount>(RunnerKeyed{.account = "acme"});
    auto row = rig.row(job);
    row.attempt = 98;
    rig.rows->save(row);
    world().during = [](Call const&) { throw std::runtime_error{"busy"}; };
    Process<TestType> process{rig};
    process.run();
    CHECK(rig.row(job).readyAt == DateTime{rig.now.value + 24h});
}

TEMPLATE_TEST_CASE("jobs runner: attempts are counted for each step", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 2});
    world().during = [](Call const&) {
        // Each step fails twice, then succeeds: three attempts each.
        if (world().calls.size() % 3 != 0) {
            throw std::runtime_error{"busy"};
        }
    };
    Process<TestType> process{rig};
    for (int turn = 0; turn < 6; ++turn) {
        process.run();
        rig.pass(15s);
    }
    CHECK(names() == Names{"a0", "a0", "a0", "a1", "a1", "a1"});
    CHECK(rig.row(job).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs runner: a step that is not repeatable and throws is called once", "[jobs][runner]", Local,
                   Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerOnce{.name = "a"});
    world().during = [](Call const&) { throw std::runtime_error{"disk full"}; };
    Process<TestType> process{rig};
    process.run();
    rig.pass(24h);
    process.run();
    CHECK(world().calls.size() == 1);
    CHECK(rig.row(job).state == JobState::Failed);
    CHECK(rig.row(job).mayHaveRun);
}

TEMPLATE_TEST_CASE("jobs runner: a refusal and a payload error are not retried", "[jobs][runner]", Local, Remote) {
    Rig rig;
    SECTION("a refusal, with its code and arguments") {
        world().during = [](Call const&) {
            throw morph::model::ActionRefusal{
                "lims.closed", {{.name = "month", .value = "2027-02"}}, "the month is closed"};
        };
        auto const job = rig.queue(RunnerSafe{.name = "a"});
        auto const once = rig.queue(RunnerOnce{.name = "b"});
        Process<TestType> process{rig};
        process.run();
        rig.pass(1min);
        process.run();
        CHECK(world().calls.size() == 2);
        CHECK(rig.row(job).state == JobState::Failed);
        CHECK(codeOf(rig.row(job)) == "lims.closed");
        REQUIRE(rig.row(job).error->args.size() == 1);
        CHECK(rig.row(job).error->args.front().name == "month");
        CHECK_FALSE(rig.row(once).mayHaveRun);
    }
    SECTION("a payload the validator refuses") {
        auto const job = rig.queue(RunnerChecked{.amount = 0});
        Process<TestType> process{rig};
        process.run();
        CHECK(world().calls.empty());
        CHECK(rig.row(job).state == JobState::Failed);
        CHECK(rig.row(job).attempt == 1);
    }
    SECTION("a payload that does not decode") {
        for (bool const keyed : {false, true}) {
            auto record = keyed ? prepare<RunnerAccount>(RunnerKeyed{.account = "a"}, {.principal = "ada"})
                                : prepare<RunnerModel>(RunnerSafe{.name = "a"}, {.principal = "ada"});
            record.payload = R"({"steps":"many"})";
            auto const job = rig.rows->insert(record);
            Process<TestType> process{rig};
            process.run();
            CHECK(world().calls.empty());
            CHECK(rig.row(job).state == JobState::Failed);
            CHECK_FALSE(rig.row(job).error->message.empty());
        }
    }
}

TEMPLATE_TEST_CASE("jobs runner: a step must move", "[jobs][runner]", Local, Remote) {
    Rig rig;
    RunnerStep step;
    std::string code;
    SECTION("neither a result nor a cursor") { code = "morph.jobs.badStep"; }
    SECTION("both") {
        step = {.result = RunnerDone{}, .next = RunnerCursor{.after = 9}};
        code = "morph.jobs.badStep";
    }
    SECTION("the cursor it was given") {
        step = {.next = RunnerCursor{.after = 1}};
        code = "morph.jobs.noProgress";
    }
    auto const job = rig.queue(RunnerOnce{.name = "a", .steps = 3});
    world().answer = [&](Call const& call) { return call.after == 1 ? std::optional{step} : std::nullopt; };
    Process<TestType> process{rig};
    process.run();
    CHECK(names() == Names{"a0", "a1"});
    CHECK(rig.row(job).state == JobState::Failed);
    CHECK(codeOf(rig.row(job)) == code);
    // Its effect is there, so a repeat asks.
    CHECK(rig.row(job).mayHaveRun);
}

TEMPLATE_TEST_CASE("jobs runner: progress is clamped to what it can be", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a"});
    morph::jobs::Progress given;
    std::int64_t done = 0;
    std::int64_t total = 0;
    SECTION("more than all") {
        given = {.done = 9, .total = 5};
        done = 5;
        total = 5;
    }
    SECTION("less than none") { given = {.done = -1, .total = -1}; }
    SECTION("an unknown total") {
        given = {.done = 9};
        done = 9;
    }
    world().answer = [&](Call const&) { return RunnerStep{.result = RunnerDone{}, .progress = given}; };
    Process<TestType> process{rig};
    process.run();
    CHECK(rig.row(job).progress.done == done);
    CHECK(rig.row(job).progress.total == total);
}

TEMPLATE_TEST_CASE("jobs runner: a cursor and a result have a largest size", "[jobs][runner]", Local, Remote) {
    Rig rig;
    std::size_t const cursorFrame = std::string_view{R"({"after":1,"pad":""})"}.size();
    std::size_t const resultFrame = std::string_view{R"({"rows":1,"pad":""})"}.size();
    for (std::size_t const past : {std::size_t{0}, std::size_t{1}}) {
        auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 2});
        world().answer = [&](Call const& call) -> std::optional<RunnerStep> {
            if (call.after == 1) {
                return std::nullopt;
            }
            return RunnerStep{.next = RunnerCursor{
                                  .after = 1, .pad = std::string((std::size_t{64} * 1024) - cursorFrame + past, 'x')}};
        };
        Process<TestType> process{rig};
        process.run();
        CHECK(codeOf(rig.row(job)) == (past == 0 ? "" : "morph.jobs.cursorTooLarge"));
        CHECK(rig.row(job).state == (past == 0 ? JobState::Succeeded : JobState::Failed));

        auto const large = rig.queue(RunnerSafe{.name = "b"});
        world().answer = [&](Call const&) {
            return RunnerStep{
                .result =
                    RunnerDone{.rows = 1, .pad = std::string((std::size_t{1024} * 1024) - resultFrame + past, 'x')}};
        };
        process.run();
        CHECK(codeOf(rig.row(large)) == (past == 0 ? "" : "morph.jobs.resultTooLarge"));
    }
}

TEMPLATE_TEST_CASE("jobs runner: a lane is held until its job ends", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const first = rig.queue(RunnerLane{.name = "a", .steps = 2});
    auto const second = rig.queue(RunnerLane{.name = "b"});
    auto process = std::make_unique<Process<TestType>>(rig);

    SECTION("between its steps") {
        process->run();
        CHECK(names() == Names{"a0", "a1", "b0"});
    }
    SECTION("while it waits to try again") {
        world().during = [](Call const& call) {
            if (world().calls.size() == 1) {
                throw std::runtime_error{call.name};
            }
        };
        process->run();
        CHECK(names() == Names{"a0"});
        rig.pass(10s);
        process->run();
        CHECK(names() == Names{"a0", "a0", "a1", "b0"});
    }
    SECTION("while it is paused, and after a restart") {
        process->askDuring(1, {&Control::pause}, first);
        process->run();
        CHECK(names() == Names{"a0"});
        CHECK(rig.row(first).state == JobState::Paused);
        process = std::make_unique<Process<TestType>>(rig);
        process->run();
        CHECK(names() == Names{"a0"});
        CHECK(process->ask(&Control::resume, first).empty());
        process->run();
        CHECK(names() == Names{"a0", "a1", "b0"});
    }
    CHECK(rig.row(second).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs runner: a retried job waits for its lane", "[jobs][runner]", Local, Remote) {
    Rig rig;
    world().during = [](Call const& call) {
        if (world().calls.size() == 1) {
            throw morph::model::ActionRefusal{"no", {}, call.name};
        }
    };
    auto const first = rig.queue(RunnerLane{.name = "a"});
    auto const second = rig.queue(RunnerLane{.name = "b", .steps = 3});
    Process<TestType> process{rig};
    process.runTo([] { return names() == Names{"a0", "b0"}; });
    CHECK(process.ask(&Control::retry, first).empty());
    process.run();
    CHECK(names() == Names{"a0", "b0", "b1", "b2", "a0"});
    CHECK(rig.row(first).state == JobState::Succeeded);
    CHECK(rig.row(second).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs runner: a slot is held for one step, not for a job", "[jobs][runner]", Local, Remote) {
    Rig rig;
    rig.queue(RunnerSafe{.name = "a", .steps = 3});
    rig.queue(RunnerSafe{.name = "b", .steps = 3});
    Process<TestType> process{rig, [](JobsConfig& jobs, auto&) { jobs.maxRunning = 1; }};
    // The clock moves with each step, as a real one does.
    world().during = [&](Call const&) { rig.pass(1ms); };
    process.run();
    CHECK(names() == Names{"a0", "b0", "a1", "b1", "a2", "b2"});
}

TEMPLATE_TEST_CASE("jobs runner: at most maxRunning steps run at once", "[jobs][runner]", Local, Remote) {
    Rig rig;
    std::size_t const slots = GENERATE(1, 2, 3);
    // Each job's step queues nothing else; how many have claimed their step is read at the first call.
    for (auto const* name : {"a", "b", "c", "d"}) {
        rig.queue(RunnerSafe{.name = name});
    }
    std::size_t claimed = 0;
    world().during = [&](Call const&) {
        claimed = std::max(claimed, rig.rows->count({.states = std::vector{JobState::Running}}));
    };
    Process<TestType> process{rig, [&](JobsConfig& jobs, auto&) { jobs.maxRunning = slots; }};
    process.run();
    CHECK(claimed == slots);
    CHECK(world().calls.size() == 4);
}

TEMPLATE_TEST_CASE("jobs runner: the states table", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 2});
    Process<TestType> process{rig};
    auto const state = [&] { return rig.row(job).state; };

    SECTION("no such job") {
        CHECK(process.ask(&Control::cancel, "job:none") == "morph.jobs.notFound");
        CHECK(process.ask(&Control::find, "job:none") == "morph.jobs.notFound");
        CHECK(process.ask(&Control::dismiss, "job:none") == "morph.jobs.notFound");
    }
    SECTION("queued") {
        // Not due yet, so that the runner leaves it.
        auto waiting = rig.row(job);
        waiting.readyAt = DateTime{rig.now.value + 1s};
        rig.rows->save(waiting);
        SECTION("cancel") {
            CHECK(process.ask(&Control::cancel, job).empty());
            CHECK(state() == JobState::Cancelled);
            process.run();
            CHECK(world().calls.empty());
        }
        SECTION("pause, twice, then resume") {
            CHECK(process.ask(&Control::pause, job).empty());
            CHECK(process.ask(&Control::pause, job).empty());
            CHECK(state() == JobState::Paused);
            process.run();
            CHECK(world().calls.empty());
            // Resumed, it is due now.
            CHECK(process.ask(&Control::resume, job).empty());
            CHECK(process.last.state == JobState::Queued);
            process.run();
            CHECK(state() == JobState::Succeeded);
        }
        SECTION("what needs an end is refused, and resume changes nothing") {
            CHECK(process.ask(&Control::retry, job) == "morph.jobs.unfinished");
            CHECK(process.ask(&Control::dismiss, job) == "morph.jobs.unfinished");
            CHECK(process.ask(&Control::resume, job).empty());
        }
    }
    SECTION("a step in flight") {
        SECTION("cancel: the step ends, and no other starts") {
            process.askDuring(1, {&Control::cancel}, job);
            process.run();
            CHECK(process.answers.back().empty());
            CHECK(process.last.requested == Requested::Cancel);
            CHECK(names() == Names{"a0"});
            CHECK(state() == JobState::Cancelled);
            CHECK(rig.row(job).progress.done == 1);
        }
        SECTION("pause keeps the cursor") {
            process.askDuring(1, {&Control::pause}, job);
            process.run();
            CHECK(process.last.requested == Requested::Pause);
            CHECK(process.last.state == JobState::Running);
            CHECK(state() == JobState::Paused);
            CHECK(rig.row(job).requested == Requested::Nothing);
            CHECK(rig.row(job).step == 2);
            SECTION("then resume goes on") {
                CHECK(process.ask(&Control::resume, job).empty());
                CHECK(process.last.state == JobState::Running);
                process.run();
                CHECK(names() == Names{"a0", "a1"});
                CHECK(state() == JobState::Succeeded);
            }
            SECTION("then cancel ends it") {
                CHECK(process.ask(&Control::cancel, job).empty());
                CHECK(state() == JobState::Cancelled);
            }
        }
        SECTION("resume withdraws a pause") {
            process.askDuring(1, {&Control::pause, &Control::resume}, job);
            process.run();
            CHECK(state() == JobState::Succeeded);
        }
        SECTION("a cancel replaces a pause") {
            process.askDuring(1, {&Control::pause, &Control::cancel}, job);
            process.run();
            CHECK(state() == JobState::Cancelled);
        }
        SECTION("a pause does not replace a cancel, and a resume does not withdraw it") {
            process.askDuring(1, {&Control::cancel, &Control::pause, &Control::resume}, job);
            process.run();
            CHECK(process.answers == Names{"", "", ""});
            CHECK(state() == JobState::Cancelled);
        }
        SECTION("what needs an end is refused") {
            process.askDuring(1, {&Control::retry, &Control::dismiss}, job);
            process.run();
            CHECK(process.answers == Names{"morph.jobs.unfinished", "morph.jobs.unfinished"});
        }
    }
    SECTION("the last step in flight: finished work wins") {
        SECTION("over a cancel") { process.askDuring(2, {&Control::cancel}, job); }
        SECTION("over a pause") { process.askDuring(2, {&Control::pause}, job); }
        process.run();
        CHECK(process.answers.back().empty());
        CHECK(state() == JobState::Succeeded);
        CHECK(rig.row(job).requested == Requested::Nothing);
    }
    SECTION("finished") {
        process.run();
        CHECK(process.ask(&Control::cancel, job) == "morph.jobs.finished");
        CHECK(process.ask(&Control::pause, job) == "morph.jobs.finished");
        CHECK(process.ask(&Control::resume, job) == "morph.jobs.finished");
        CHECK(process.ask(&Control::retry, job) == "morph.jobs.notFailed");
        CHECK(process.ask(&Control::find, job).empty());
        CHECK(process.ask(&Control::dismiss, job).empty());
        CHECK_FALSE(rig.rows->find(job));
    }
}

TEMPLATE_TEST_CASE("jobs runner: a step that fails for good ends a job that was to be cancelled or paused",
                   "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerOnce{.name = "a"});
    Process<TestType> process{rig};
    Control::Answer const ignore = [](auto const&) {};
    SECTION("cancelled") {
        // The request reaches the runner before the step's end does.
        world().during = [&](Call const&) {
            process.jobs().cancel(job, ignore);
            throw std::runtime_error{"disk full"};
        };
        process.run();
        CHECK(rig.row(job).state == JobState::Cancelled);
        CHECK_FALSE(rig.row(job).error);
    }
    SECTION("failed") {
        world().during = [&](Call const&) {
            process.jobs().pause(job, ignore);
            throw std::runtime_error{"disk full"};
        };
        process.run();
        CHECK(rig.row(job).state == JobState::Failed);
        CHECK(rig.row(job).requested == Requested::Nothing);
    }
}

TEMPLATE_TEST_CASE("jobs runner: what was stored before a crash is applied in order", "[jobs][runner]", Local,
                   Remote) {
    Rig rig;
    auto const once = rig.queue(RunnerOnce{.name = "a", .steps = 2});
    auto const safe = rig.queue(RunnerSafe{.name = "b", .steps = 2});
    bool const cancel = GENERATE(true, false);
    {
        Process<TestType> process{rig};
        process.runTo([] { return world().calls.size() == 2; });
        // Both steps have run; neither outcome is stored.
        for (auto const& jobId : {once, safe}) {
            auto row = rig.row(jobId);
            REQUIRE(row.attempt == 1);
        }
        process.crash();
    }
    for (auto const& jobId : {once, safe}) {
        auto row = rig.row(jobId);
        row.requested = cancel ? Requested::Cancel : Requested::Pause;
        rig.rows->save(row);
    }
    Process<TestType> process{rig};
    process.run();
    CHECK(world().calls.size() == 2);
    if (cancel) {
        CHECK(rig.row(once).state == JobState::Cancelled);
        CHECK(rig.row(safe).state == JobState::Cancelled);
    } else {
        // An interruption that fails the job comes before a pause.
        CHECK(rig.row(once).state == JobState::Failed);
        CHECK(rig.row(safe).state == JobState::Paused);
    }
}

TEMPLATE_TEST_CASE("jobs runner: a cancel stops a Task handler, a pause does not", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerWaitOnce{.name = "a"});
    Process<TestType> process{rig};
    process.park();
    process.run();
    REQUIRE(world().calls.size() == 1);
    SECTION("cancel") {
        CHECK(process.ask(&Control::cancel, job).empty());
        process.run();
        CHECK(world().stopped == 1);
        CHECK(rig.row(job).state == JobState::Cancelled);
    }
    SECTION("pause") {
        CHECK(process.ask(&Control::pause, job).empty());
        process.run();
        CHECK(world().stopped == 0);
        CHECK(rig.row(job).state == JobState::Running);
        Process<TestType>::give("a");
        process.run();
        CHECK(rig.row(job).state == JobState::Succeeded);
    }
}

TEMPLATE_TEST_CASE("jobs runner: a step past its timeout is stopped and counts as a failed attempt", "[jobs][runner]",
                   Local, Remote) {
    Rig rig;
    bool const repeatable = GENERATE(true, false);
    auto const job = repeatable ? rig.queue(RunnerWaitSafe{.name = "a"}) : rig.queue(RunnerWaitOnce{.name = "a"});
    Process<TestType> process{rig};
    process.park();
    process.run();
    REQUIRE(waitUntil([&] { return process.pool.runAll(), world().stopped == 1; }));
    process.run();
    auto const row = rig.row(job);
    CHECK(codeOf(row) == "morph.jobs.timeout");
    CHECK(row.state == (repeatable ? JobState::Running : JobState::Failed));
    CHECK(row.attempt == 1);
    CHECK(row.mayHaveRun != repeatable);
}

TEMPLATE_TEST_CASE("jobs runner: a store that throws loses no job and repeats no step", "[jobs][runner]", Local,
                   Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerOnce{.name = "a", .steps = 2});
    Process<TestType> process{rig};
    int calls = 0;
    // Every call of the store in turn throws once.
    int const failing = GENERATE(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    process.store->before = [&](std::string_view, JobRecord const*) {
        calls += 1;
        if (calls == failing) {
            throw std::runtime_error{"database is locked"};
        }
    };
    // Each wake retries at once.
    for (int turn = 0; turn < 4; ++turn) {
        process.run();
    }
    CHECK(names() == Names{"a0", "a1"});
    CHECK(rig.row(job).state == JobState::Succeeded);
    CHECK_FALSE(rig.row(job).mayHaveRun);
}

TEMPLATE_TEST_CASE("jobs runner: a store that stays broken after a step keeps its outcome, slot and lane",
                   "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerOnce{.name = "a"});
    Process<TestType> process{rig, [](JobsConfig& jobs, auto&) { jobs.maxRunning = 1; }};
    bool broken = false;
    process.store->before = [&](std::string_view call, JobRecord const*) {
        if (broken && call == "save") {
            throw std::runtime_error{"database is locked"};
        }
    };
    world().during = [&](Call const&) { broken = true; };
    process.run();
    process.run();
    auto const other = rig.queue(RunnerSafe{.name = "b"});
    process.run();
    CHECK(names() == Names{"a0"});
    CHECK(rig.row(job).state == JobState::Running);
    CHECK(process.ask(&Control::cancel, job) == "morph.jobs.finished");
    CHECK(process.ask(&Control::dismiss, job) == "morph.jobs.unfinished");

    world().during = nullptr;
    broken = false;
    process.run();
    CHECK(names() == Names{"a0", "b0"});
    CHECK(rig.row(job).state == JobState::Succeeded);
    CHECK(rig.row(other).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs runner: a verb the store refuses changes nothing", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 2});
    Process<TestType> process{rig};
    process.runTo([] { return world().calls.size() == 1; });
    process.store->before = [](std::string_view call, JobRecord const*) {
        if (call == "save") {
            throw std::runtime_error{"database is locked"};
        }
    };
    CHECK(process.ask(&Control::cancel, job) == "database is locked");
    process.store->before = nullptr;
    process.run();
    CHECK(rig.row(job).state == JobState::Succeeded);
}

namespace {
struct RunnerMigration {
    RunnerMigration() {
        morph::journal::defaultPayloadMigrations().add(
            "Runner_Model", "Runner_Safe", "old-shape", [](std::string_view) {
                return std::string{R"({"name":"moved","steps":2,"resume":{"after":1,"pad":""}})"};
            });
        morph::journal::defaultPayloadMigrations().add(
            "Runner_Model", "Runner_Safe", "bad-shape",
            [](std::string_view) -> std::string { throw std::runtime_error{"cannot read it"}; });
    }
};
// NOLINTNEXTLINE(cert-err58-cpp,bugprone-throwing-static-initialization): a throw ends the test program at its start.
RunnerMigration const kMigration;
}  // namespace

TEMPLATE_TEST_CASE("jobs runner: a payload of another build is migrated or not run", "[jobs][runner]", Local, Remote) {
    Rig rig;
    auto record = prepare<RunnerModel>(RunnerSafe{.name = "a"}, {.principal = "ada"});
    std::string code;
    Names calls;
    SECTION("with a migration, cursor included") {
        record.schema = "old-shape";
        calls = {"moved1"};
    }
    SECTION("without one") {
        record.schema = "unknown-shape";
        code = "morph.jobs.payloadChanged";
    }
    SECTION("with one that throws") {
        record.schema = "bad-shape";
        code = "morph.jobs.payloadChanged";
    }
    SECTION("an action that is no job here") {
        record.actionType = "Runner_Gone";
        code = "morph.jobs.unknownAction";
    }
    auto const job = rig.rows->insert(record);
    Process<TestType> process{rig};
    process.run();
    CHECK(names() == calls);
    CHECK(codeOf(rig.row(job)) == code);
    CHECK(rig.row(job).state == (code.empty() ? JobState::Succeeded : JobState::Failed));
    if (code.empty()) {
        // The row is stored in the new shape, so it is not migrated again.
        CHECK(rig.row(job).schema == morph::model::ActionTraits<RunnerSafe>::payloadSchema());
    }
    CHECK_FALSE(rig.row(job).mayHaveRun);
}

TEMPLATE_TEST_CASE("jobs runner: ended jobs are removed when they expire, and past the bound of their principal",
                   "[jobs][runner]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig, [](JobsConfig& jobs, auto&) { jobs.maxKeptPerPrincipal = 2; }};
    SECTION("at exactly keepFor") {
        auto const job = rig.queue(RunnerSafe{.name = "a"});
        process.run();
        rig.pass(1h - 1ms);
        process.run();
        CHECK(rig.rows->find(job));
        rig.pass(1ms);
        process.run();
        CHECK_FALSE(rig.rows->find(job));
    }
    SECTION("the oldest past the bound, of one principal only") {
        auto const other = rig.queue(RunnerSafe{.name = "x"}, "bob");
        auto const first = rig.queue(RunnerSafe{.name = "a"});
        rig.queue(RunnerSafe{.name = "b"});
        process.run();
        CHECK(rig.rows->find(first));
        rig.queue(RunnerSafe{.name = "c"});
        process.run();
        CHECK_FALSE(rig.rows->find(first));
        CHECK(rig.rows->find(other));
        CHECK(rig.rows->count({}) == 3);
    }
}

TEMPLATE_TEST_CASE("jobs runner: a committed row runs without a wake", "[jobs][runner]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig, [](JobsConfig& jobs, auto&) { jobs.pollInterval = 10ms; }};
    process.run();
    auto const job = rig.queue(RunnerSafe{.name = "a"});
    REQUIRE(waitUntil([&] { return process.pool.runAll(), rig.row(job).state == JobState::Succeeded; }));
}

TEMPLATE_TEST_CASE("jobs runner: a configuration outside its range is refused by name", "[jobs][runner]", Local,
                   Remote) {
    Rig rig;
    auto const refused = [&](std::function<void(JobsConfig&)> const& change) {
        try {
            Process<TestType> const process{rig, [&](JobsConfig& jobs, auto&) { change(jobs); }};
        } catch (std::invalid_argument const& error) {
            return std::string{error.what()};
        }
        return std::string{};
    };
    CHECK(refused([](auto& jobs) { jobs.store = nullptr; }).contains("store"));
    CHECK(refused([](auto& jobs) { jobs.maxRunning = 0; }).contains("maxRunning"));
    CHECK(refused([](auto& jobs) { jobs.maxRunning = 65; }).contains("maxRunning"));
    CHECK(refused([](auto& jobs) { jobs.maxRunning = 64; }).empty());
    CHECK(refused([](auto& jobs) { jobs.maxKeptPerPrincipal = 0; }).contains("maxKeptPerPrincipal"));
    CHECK(refused([](auto& jobs) { jobs.pollInterval = 9ms; }).contains("pollInterval"));
    CHECK(refused([](auto& jobs) { jobs.pollInterval = 60'001ms; }).contains("pollInterval"));
    CHECK(refused([](auto& jobs) { jobs.pollInterval = 10ms; }).empty());
    CHECK(refused([](auto& jobs) { jobs.shutdownGrace = -1ms; }).contains("shutdownGrace"));
    CHECK(refused([](auto& jobs) { jobs.shutdownGrace = 60'001ms; }).contains("shutdownGrace"));
    CHECK(refused([](auto& jobs) { jobs.shutdownGrace = 60s; }).empty());
}

TEST_CASE("jobs runner: LocalBackend stops its steps when it goes", "[jobs][runner]") {
    Rig rig;
    auto const safe = rig.queue(RunnerWaitSafe{.name = "a"});
    auto const once = rig.queue(RunnerWaitOnce{.name = "b"});
    {
        Process<Local> process{rig};
        process.park();
        process.run();
        REQUIRE(world().calls.size() == 2);
        process.end();
        CHECK(world().stopped == 2);
    }
    // The attempt of a repeatable step is given back.
    CHECK(rig.row(safe).state == JobState::Running);
    CHECK(rig.row(safe).attempt == 0);
    CHECK(rig.row(once).state == JobState::Failed);
    CHECK(codeOf(rig.row(once)) == "morph.jobs.interrupted");
    CHECK(rig.row(once).mayHaveRun);
}

TEST_CASE("jobs runner: LocalBackend takes its jobs once, and answers a verb without them", "[jobs][runner]") {
    Rig const rig;
    StepExecutor pool;
    auto backend = std::make_unique<morph::backend::LocalBackend>(pool);
    bool refused = false;
    backend->jobs().find("job:x", [&](auto const& job) { refused = !job.has_value(); });
    CHECK(refused);
    backend->wakeJobs();
    backend->setJobs({.store = rig.rows});
    CHECK_THROWS_AS(backend->setJobs({.store = rig.rows}), std::logic_error);
    pool.runAll();
    backend.reset();
    pool.runAll();
}

TEST_CASE("jobs runner: RemoteServer asks for the job's rights at every step", "[jobs][runner]") {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 2});
    Process<Remote> process{rig};
    std::string const pair = "Runner_Model/Runner_Safe";
    SECTION("authorizeJob") {
        world().during = [&](Call const&) { process.authorizer->allow = false; };
    }
    SECTION("authorizeInstance") {
        world().during = [&](Call const&) { process.authorizer->allowInstance = false; };
    }
    process.run();
    CHECK(names() == Names{"a0"});
    CHECK(rig.row(job).state == JobState::Failed);
    CHECK(codeOf(rig.row(job)) == "morph.jobs.unauthorized");
    CHECK_FALSE(rig.row(job).mayHaveRun);
    CHECK(process.authorizer->lastPair == pair);
    REQUIRE(process.authorizer->asked.size() == 2);
    CHECK(process.authorizer->asked.front().principal == "ada");
    CHECK(process.authorizer->asked.front().token.empty());
}

TEST_CASE("jobs runner: an authorizer that says nothing about jobs refuses them", "[jobs][runner]") {
    struct Plain final : morph::session::IAuthorizer {
        [[nodiscard]] bool authorize(morph::session::Context const&, std::string_view,
                                     std::string_view) const override {
            return true;
        }
    };
    CHECK_FALSE(Plain{}.authorizeJob({}, "M", "A"));
    CHECK(morph::session::AllowAllAuthorizer{}.authorizeJob({}, "M", "A"));
}

TEST_CASE("jobs runner: a step the server has no room for runs later and counts no attempt", "[jobs][runner]") {
    Rig rig;
    auto const job = rig.queue<RunnerAccount>(RunnerKeyed{.account = "acme"});
    Process<Remote> process{rig, [](JobsConfig&, auto& config) { config.limits.maxLiveModels = 1; }};
    std::uint64_t taken = 0;
    process.server->handle(morph::wire::encode(morph::wire::makeRegister("Runner_Model")),
                           [&](std::string const& text) { taken = morph::wire::decode(text).modelId; });
    process.run();
    REQUIRE(taken != 0);
    CHECK(world().calls.empty());
    CHECK(rig.row(job).attempt == 0);
    CHECK(rig.row(job).readyAt == DateTime{rig.now.value + 10s});
    CHECK_FALSE(rig.row(job).mayHaveRun);

    process.server->handle(morph::wire::encode(morph::wire::makeDeregister(taken)), [](std::string const&) {});
    process.pool.runAll();
    rig.pass(10s);
    process.run();
    CHECK(names() == Names{"acme0"});
    CHECK(rig.row(job).state == JobState::Succeeded);
}

TEST_CASE("jobs runner: users' calls do not take a job's slot", "[jobs][runner]") {
    Rig rig;
    auto const job = rig.queue(RunnerWaitOnce{.name = "a"});
    auto const other = rig.queue(RunnerSafe{.name = "b"});
    Process<Remote> process{rig, [](JobsConfig&, auto& config) { config.limits.maxInFlightExecutes = 1; }};
    process.park();
    process.run();
    CHECK(rig.row(other).state == JobState::Succeeded);
    CHECK(rig.row(job).state == JobState::Running);
    Process<Remote>::give("a");
    process.run();
    CHECK(rig.row(job).state == JobState::Succeeded);
}

TEST_CASE("jobs runner: the first envelope starts the jobs of a server nobody woke", "[jobs][runner]") {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a"});
    Process<Remote> process{rig};
    process.pool.runAll();
    CHECK(world().calls.empty());
    process.server->handle(morph::wire::encode(morph::wire::makeHello()), [](std::string const&) {});
    process.pool.runAll();
    CHECK(rig.row(job).state == JobState::Succeeded);
}

TEST_CASE("jobs runner: a drain waits until a step's outcome is stored", "[jobs][runner]") {
    Rig rig;
    auto const job = rig.queue(RunnerSafe{.name = "a", .steps = 2});
    Process<Remote> process{rig};
    process.runTo([] { return world().calls.size() == 1; });
    std::optional<bool> drained;
    std::optional<std::int64_t> storedStep;
    process.server->beginShutdown();
    process.server->drainedWithin(1h, process.pool)
        .then([&](bool value) {
            drained = value;
            storedStep = rig.row(job).step;
        })
        .onError([](auto const&) {});
    bool broken = true;
    process.store->before = [&](std::string_view call, JobRecord const*) {
        if (broken && call == "save") {
            throw std::runtime_error{"database is locked"};
        }
    };
    process.pool.runAll();
    CHECK_FALSE(drained);
    broken = false;
    process.run();
    CHECK(drained == true);
    CHECK(storedStep == 2);
    // No step starts after the shutdown began.
    CHECK(names() == Names{"a0"});
    CHECK(rig.row(job).state == JobState::Running);
}

TEST_CASE("jobs runner: a shutdown stops only a repeatable Task handler, after the grace", "[jobs][runner]") {
    Rig rig;
    auto const safe = rig.queue(RunnerWaitSafe{.name = "a"});
    auto const once = rig.queue(RunnerWaitOnce{.name = "b"});
    auto const grace = GENERATE(0ms, 20ms);
    Process<Remote> process{rig, [&](JobsConfig& jobs, auto&) { jobs.shutdownGrace = grace; }};
    process.park();
    process.run();
    REQUIRE(world().calls.size() == 2);
    process.server->beginShutdown();
    if (grace == 0ms) {
        process.pool.runAll();
    } else {
        REQUIRE(waitUntil([&] { return process.pool.runAll(), world().stopped > 0; }));
        process.pool.runAll();
    }
    CHECK(world().stopped == 1);
    CHECK(rig.row(safe).state == JobState::Running);
    CHECK(rig.row(safe).attempt == 0);
    Process<Remote>::give("b");
    process.pool.runAll();
    CHECK(rig.row(once).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs runner: what a step changes is announced", "[jobs][runner]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig};
    std::vector<std::string> changed;
    if constexpr (TestType::remote) {
        struct Observer final : morph::effects::IChangeObserver {
            explicit Observer(std::vector<std::string>& into) : records{&into} {}
            void bind(morph::effects::AnnounceSink /*sink*/) override {}
            void changed(morph::effects::Changes const& changes) override {
                for (auto const& change : changes.records) {
                    records->push_back(change.record);
                }
            }
            std::vector<std::string>* records;
        };
        process.server->attach(std::make_shared<Observer>(changed));
    } else {
        process.local->setEventHandler(
            [&](morph::wire::EventBody const& event) {
                changed.emplace_back(event.payload.str.contains("Runner_Entry") ? "Runner_Entry" : event.payload.str);
            },
            &process.pool);
    }
    process.pool.runAll();
    rig.queue(RunnerSafe{.name = "a", .steps = 2});
    process.run();
    CHECK(changed == Names{"Runner_Entry", "Runner_Entry"});
}

TEST_CASE("jobs runner: on several threads each step runs once, over a drain and a restart", "[jobs][runner]") {
    auto const rows = std::make_shared<MemoryJobStore>();
    constexpr std::int64_t kJobs = 30;
    constexpr std::int64_t kSteps = 5;
    countedSteps() = 0;
    std::vector<std::string> jobs;
    jobs.reserve(static_cast<std::size_t>(kJobs));
    for (std::int64_t job = 0; job < kJobs; ++job) {
        jobs.push_back(
            rows->insert(prepare<RunnerModel>(RunnerCounted{.steps = kSteps}, {.principal = std::to_string(job)})));
    }
    morph::exec::ThreadPoolExecutor pool{4};
    StepExecutor replies;
    auto const start = [&] {
        morph::backend::ServerConfig config;
        config.jobs = JobsConfig{.store = rows, .maxRunning = 3, .pollInterval = 10ms};
        auto server = std::make_shared<morph::backend::RemoteServer>(pool, nullptr, config);
        server->wakeJobs();
        return server;
    };
    auto const stop = [&](std::shared_ptr<morph::backend::RemoteServer> const& server) {
        int drained = -1;
        server->beginShutdown();
        server->drainedWithin(10s, replies)
            .then([&](bool value) { drained = value ? 1 : 0; })
            .onError([](std::exception_ptr const&) {});
        REQUIRE(waitUntil([&] { return replies.runAll(), drained != -1; }));
        CHECK(drained == 1);
        server->stopTimers();
    };
    auto server = start();
    REQUIRE(waitUntil([] { return countedSteps() >= kJobs; }));
    // Verbs from another thread than the runner's.
    for (auto const& job : jobs) {
        server->jobs().pause(job, [](auto const&) {});
        server->jobs().resume(job, [](auto const&) {});
    }
    stop(server);
    server.reset();
    CHECK(rows->count({.states = std::vector{JobState::Failed}}) == 0);

    server = start();
    REQUIRE(waitUntil(
        [&] { return rows->count({.states = std::vector{JobState::Succeeded}}) == static_cast<std::size_t>(kJobs); }));
    CHECK(countedSteps() == kJobs * kSteps);
    stop(server);
    server.reset();
}

TEST_CASE("jobs runner: a step gives its shared instance back on every way out", "[jobs][runner]") {
    Rig rig;
    rig.queue<RunnerAccount>(RunnerKeyed{.account = "acme"});
    Process<Remote> process{rig};
    SECTION("a result") {}
    SECTION("a throw") {
        world().during = [](Call const&) { throw std::runtime_error{"busy"}; };
    }
    SECTION("a refusal by the authorizer") { process.authorizer->allowInstance = false; }
    process.run();
    std::optional<std::size_t> live;
    process.server->health(process.pool)
        .then([&](morph::backend::HealthStatus const& health) { live = health.liveModels; })
        .onError([](std::exception_ptr const&) {});
    process.pool.runAll();
    CHECK(live == 0);
}
