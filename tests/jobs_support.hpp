// SPDX-License-Identifier: Apache-2.0
//
// What the tests of a backend's jobs share: rows that outlive a process, and a process, `LocalBackend` or
// `RemoteServer`, that runs on one thread with an injected clock.

#pragma once

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/confirmation.hpp>
#include <morph/core/remote.hpp>
#include <morph/jobs/job.hpp>
#include <morph/jobs/job_store.hpp>
#include <morph/jobs/jobs.hpp>
#include <morph/jobs/jobs_config.hpp>
#include <morph/jobs/jobs_control.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/file_store.hpp>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "test_support.hpp"

namespace jobs_test {

using namespace std::chrono_literals;
using morph::jobs::IJobStore;
using morph::jobs::JobRecord;
using morph::jobs::JobsConfig;
using morph::jobs::MemoryJobStore;
using morph::jobs::prepare;
using morph::testing::StepExecutor;
using morph::time::DateTime;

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
    [[nodiscard]] std::vector<morph::jobs::ScheduleState> schedules() override {
        check("schedules", nullptr);
        return _rows->schedules();
    }
    void saveSchedule(morph::jobs::ScheduleState const& state) override {
        check("saveSchedule", nullptr);
        _rows->saveSchedule(state);
    }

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

/// Refuses the calls named in `refused`, and vouches for whoever a token names.
struct RightsAuthorizer final : morph::session::IAuthorizer {
    [[nodiscard]] std::optional<std::string> authenticate(morph::session::Context const& ctx) const override {
        return ctx.token.empty() ? std::nullopt : std::optional{ctx.token.substr(kTokenPrefix.size())};
    }
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view modelType,
                                 std::string_view actionType) const override {
        return !refused.contains(std::string{modelType} + "/" + std::string{actionType});
    }
    [[nodiscard]] bool operatesJobs(morph::session::Context const& ctx, std::string_view modelType,
                                    std::string_view actionType) const override {
        if (operatesThrows) {
            throw std::runtime_error{"the rights are unavailable"};
        }
        return operators.contains(ctx.principal + ":" + std::string{modelType} + "/" + std::string{actionType});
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
        if (instanceThrows) {
            throw std::runtime_error{"the rights are unavailable"};
        }
        return allowInstance;
    }
    /// What a caller's token begins with; the principal follows.
    static constexpr std::string_view kTokenPrefix = "secret-";
    std::set<std::string> refused;
    /// `<principal>:<model>/<action>`.
    std::set<std::string> operators;
    mutable std::vector<morph::session::Context> asked;
    mutable std::string lastPair;
    bool allow = true;
    bool allowInstance = true;
    bool instanceThrows = false;
    bool operatesThrows = false;
};

/// The rows and the clock, which every process of a test shares.
struct Rows {
    Rows() = default;
    ~Rows() = default;
    Rows(Rows const&) = delete;
    Rows& operator=(Rows const&) = delete;
    Rows(Rows&&) = delete;
    Rows& operator=(Rows&&) = delete;

    DateTime now = DateTime{std::chrono::sys_days{std::chrono::year{2027} / 3 / 1} + 8h};
    morph::time::ScopedNowOverride clock{[this] { return now; }};
    std::shared_ptr<MemoryJobStore> rows = std::make_shared<MemoryJobStore>();

    template <typename Model, typename Action>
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
    explicit Process(Rows& rig, std::function<void(JobsConfig&, morph::backend::ServerConfig&)> const& change = {})
        : store{std::make_shared<ProcessStore>(rig.rows)} {
        morph::backend::ServerConfig config;
        JobsConfig jobs{.store = store, .files = files, .pollInterval = 60s, .shutdownGrace = 0ms};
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
            // The backend's destructor waits for what is queued on its strands, and this thread is their pool.
            pool.runAll();
            bridge.reset();
        }
        pool.runAll();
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
    std::vector<std::string> answers;
    /// The job of the last accepted ask.
    JobRecord last;

    StepExecutor pool;
    std::shared_ptr<ProcessStore> store;
    std::shared_ptr<morph::ui::IFileStore> files = std::make_shared<morph::ui::MemoryFileStore>();
    std::shared_ptr<RightsAuthorizer> authorizer = std::make_shared<RightsAuthorizer>();
    std::shared_ptr<morph::backend::RemoteServer> server;
    std::unique_ptr<morph::bridge::Bridge> bridge;
    morph::backend::LocalBackend* local = nullptr;
};

/// Does @p work while another thread runs @p pool: a simulated backend waits for the server when it makes and drops a
/// model.
inline void pumped(morph::testing::StepExecutor& pool, std::function<void()> const& work) {
    std::jthread const pump{[&pool](std::stop_token const& stop) {
        while (!stop.stop_requested()) {
            if (!pool.runOne()) {
                std::this_thread::yield();
            }
        }
    }};
    work();
}

/// Someone who calls `morph.Jobs`, over their own connection where the backend is a server.
template <typename Backend>
class Client {
public:
    Client(Process<Backend>& process, std::string principal) : _process{process}, _principal{std::move(principal)} {
        if constexpr (Backend::remote) {
            auto remote = std::make_unique<morph::backend::SimulatedRemoteBackend>(*process.server);
            _own = std::make_unique<morph::bridge::Bridge>(std::move(remote), process.pool);
        }
        auto& bridge = Backend::remote ? *_own : *process.bridge;
        signIn(bridge);
        pumped(process.pool, [&] {
            _jobs = std::make_unique<morph::bridge::BridgeHandler<morph::jobs::Jobs>>(bridge, &process.pool);
        });
    }
    // NOLINTNEXTLINE(bugprone-exception-escape): a throw while a test's client ends is a failure of the test program.
    ~Client() {
        pumped(_process.pool, [&] {
            _jobs.reset();
            _own.reset();
        });
        _process.pool.runAll();
    }
    Client(Client const&) = delete;
    Client& operator=(Client const&) = delete;
    Client(Client&&) = delete;
    Client& operator=(Client&&) = delete;

    /// Calls @p action and runs until its reply. `code` is then empty, or what refused it.
    template <typename Action>
    std::optional<typename morph::model::ActionTraits<Action>::Result> call(Action action,
                                                                            morph::session::Answers answers = {}) {
        // The clients of a local backend share its bridge.
        signIn(Backend::remote ? *_own : *_process.bridge);
        std::optional<typename morph::model::ActionTraits<Action>::Result> result;
        bool done = false;
        code.clear();
        args.clear();
        question.reset();
        _jobs->executeWithAnswers(std::move(action), std::move(answers))
            .then([&](morph::model::ActionTraits<Action>::Result const& value) {
                result = value;
                done = true;
            })
            .onError([&](std::exception_ptr const& error) {
                refused(error);
                done = true;
            });
        // NOLINTNEXTLINE(bugprone-infinite-loop): the reply ends it.
        while (!done) {
            REQUIRE(_process.pool.runOne());
        }
        return result;
    }
    /// Calls @p action, and says what refused it.
    template <typename Action>
    std::string codeOf(Action action) {
        static_cast<void>(call(std::move(action)));
        return code;
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the tests read them.
    std::string code;
    std::vector<morph::model::RefusalArg> args;
    std::optional<morph::model::Question> question;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    void signIn(morph::bridge::Bridge& bridge) const {
        morph::session::Context session;
        session.principal = _principal;
        session.token = _principal.empty() ? "" : std::string{RightsAuthorizer::kTokenPrefix} + _principal;
        session.locale = "de";
        session.metadata["tenant"] = "north";
        bridge.setDefaultSession(session);
    }
    void refused(std::exception_ptr const& error) {
        try {
            std::rethrow_exception(error);
        } catch (morph::model::ConfirmationRequired const& asked) {
            code = asked.code();
            args = asked.args();
            question = asked.question();
        } catch (morph::model::ActionRefusal const& refusal) {
            code = refusal.code();
            args = refusal.args();
        } catch (std::exception const& other) {
            code = other.what();
        }
    }

    Process<Backend>& _process;
    std::string _principal;
    std::unique_ptr<morph::bridge::Bridge> _own;
    std::unique_ptr<morph::bridge::BridgeHandler<morph::jobs::Jobs>> _jobs;
};

using Control = morph::jobs::JobsControl;

}  // namespace jobs_test
