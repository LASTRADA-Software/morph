// SPDX-License-Identifier: Apache-2.0
//
// The actions of `morph.Jobs`: who may start, see and change a job, and who is told of it. Whatever needs no
// authorizer runs on `LocalBackend` and `RemoteServer` from one body. See `docs/spec/core/jobs.md`.

#include <algorithm>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/changes.hpp>
#include <morph/core/confirmation.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/forms/forms.hpp>
#include <morph/jobs/job.hpp>
#include <morph/jobs/jobs.hpp>
#include <morph/jobs/jobs_config.hpp>
#include <morph/jobs/schedule.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/session/session.hpp>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "jobs_support.hpp"
#include "test_support.hpp"

using namespace jobs_test;
using morph::jobs::CancelJob;
using morph::jobs::DismissJob;
using morph::jobs::Every;
using morph::jobs::GetJob;
using morph::jobs::GetJobResult;
using morph::jobs::JobError;
using morph::jobs::Jobs;
using morph::jobs::JobState;
using morph::jobs::JobView;
using morph::jobs::ListJobs;
using morph::jobs::ListSchedules;
using morph::jobs::PauseJob;
using morph::jobs::PauseSchedule;
using morph::jobs::ResumeJob;
using morph::jobs::ResumeSchedule;
using morph::jobs::RetryJob;
using morph::jobs::RunScheduleNow;
using morph::jobs::Start;
using morph::jobs::Step;
using morph::model::ActionTraits;

// File-scope, not anonymous-namespaced: glaze's reflection of an action needs a type with linkage.
// NOLINTBEGIN(misc-use-internal-linkage)

/// Refuses an amount above 1000.
struct SmallAmounts;

/// Copies `count` rows, one a step.
struct ClientCopy {
    std::string name;
    std::int64_t count = 1;
    std::int64_t doubled = 0;
    std::optional<std::int64_t> resume;

    using guard = SmallAmounts;
    static constexpr auto computedFields =
        morph::forms::computeList(morph::forms::computed<&ClientCopy::doubled, &ClientCopy::count>(
            [](auto const& copy) { return copy.count * 2; }));
    [[nodiscard]] bool validate() const { return count >= 1; }
};
struct SmallAmounts {
    static void check(ClientCopy const& action) {
        if (action.count > 1000) {
            throw morph::model::ActionRefusal{"client.tooLarge", {}, "at most 1000"};
        }
    }
};
struct ClientCopied {
    std::int64_t rows = 0;
    std::int64_t doubled = 0;
    std::string by;
    std::string locale;
    std::string tenant;
};
/// A job of one step that may not be repeated.
struct ClientSend {
    std::string name;
};
struct ClientSent {
    int mails = 0;
};
struct ClientModel {
    Step<ClientCopied, std::int64_t> execute(ClientCopy const& action);
    ClientSent execute(ClientSend const& action);
};
/// A job no client may start.
struct ClientNightly {
    int days = 1;
};
struct ClientNightModel {
    ClientSent execute(ClientNightly const& action);
};
// NOLINTEND(misc-use-internal-linkage)

template <>
struct morph::model::ModelFacts<ClientModel> {
    static constexpr bool stateless = true;
};
template <>
struct morph::model::ModelFacts<ClientNightModel> {
    static constexpr bool stateless = true;
};
BRIDGE_REGISTER_MODEL(ClientModel, "Client_Model")
BRIDGE_REGISTER_ACTION(ClientModel, ClientCopy, "Client_Copy")
BRIDGE_REGISTER_ACTION(ClientModel, ClientSend, "Client_Send")
BRIDGE_REGISTER_JOB(ClientModel, ClientCopy,
                    (morph::jobs::JobOptions{
                        .startable = true, .lane = morph::jobs::Lane::PerPrincipal, .repeat = morph::jobs::Repeat{}}))
BRIDGE_REGISTER_JOB(ClientModel, ClientSend, (morph::jobs::JobOptions{.startable = true}))
BRIDGE_REGISTER_MODEL(ClientNightModel, "Client_NightModel")
BRIDGE_REGISTER_ACTION(ClientNightModel, ClientNightly, "Client_Nightly")
BRIDGE_REGISTER_JOB(ClientNightModel, ClientNightly)

namespace {

/// Called at the start of every step.
std::function<void()>& duringStep() {
    static std::function<void()> call;
    return call;
}

struct Rig : Rows {
    Rig() { duringStep() = nullptr; }
    [[nodiscard]] std::vector<JobRecord> all() const { return rows->list({.oldestFirst = true}); }
    /// Stores a job of @p state that nothing is about to run.
    std::string hold(JobState state, std::string const& principal = "ada") {
        auto row = this->row(queue<ClientModel>(ClientSend{.name = "held"}, principal));
        row.state = state;
        row.readyAt = DateTime{now.value + 24h};
        rows->save(row);
        return row.id;
    }
};

/// Does @p work while another thread runs @p pool: a simulated backend waits for the server when it makes and drops a
/// model.
void pumped(morph::testing::StepExecutor& pool, std::function<void()> const& work) {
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
        pumped(process.pool,
               [&] { _jobs = std::make_unique<morph::bridge::BridgeHandler<Jobs>>(bridge, &process.pool); });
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
    std::optional<typename ActionTraits<Action>::Result> call(Action action, morph::session::Answers answers = {}) {
        // The clients of a local backend share its bridge.
        signIn(Backend::remote ? *_own : *_process.bridge);
        std::optional<typename ActionTraits<Action>::Result> result;
        bool done = false;
        code.clear();
        args.clear();
        question.reset();
        _jobs->executeWithAnswers(std::move(action), std::move(answers))
            .then([&](ActionTraits<Action>::Result const& value) {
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
    std::unique_ptr<morph::bridge::BridgeHandler<Jobs>> _jobs;
};

std::vector<std::string> idsOf(std::vector<JobView> const& jobs) {
    std::vector<std::string> ids;
    ids.reserve(jobs.size());
    for (auto const& job : jobs) {
        ids.push_back(job.id);
    }
    return ids;
}

using Ids = std::vector<std::string>;

}  // namespace

Step<ClientCopied, std::int64_t> ClientModel::execute(ClientCopy const& action) {
    if (duringStep()) {
        duringStep()();
    }
    auto const done = action.resume.value_or(0) + 1;
    morph::jobs::Progress const progress{.done = done, .total = action.count, .code = "client.copying"};
    if (done < action.count) {
        return {.next = done, .progress = progress};
    }
    auto const* const session = morph::session::current();
    return {.result = ClientCopied{.rows = done,
                                   .doubled = action.doubled,
                                   .by = session->principal,
                                   .locale = session->locale,
                                   .tenant = session->metadata.at("tenant")},
            .progress = progress};
}

ClientSent ClientModel::execute(ClientSend const& /*action*/) {
    if (duringStep()) {
        duringStep()();
    }
    return {.mails = 1};
}

ClientSent ClientNightModel::execute(ClientNightly const& /*action*/) { return {.mails = 2}; }

TEMPLATE_TEST_CASE("jobs clients: a started job runs as its caller and keeps its result", "[jobs][clients]", Local,
                   Remote) {
    Rig rig;
    Process<TestType> process{rig};
    Client<TestType> ada{process, "ada"};
    auto const started = ada.call(Start{ClientCopy{.name = "x", .count = 3}});
    REQUIRE(started);
    CHECK(started->state == "queued");
    CHECK(started->model == "Client_Model");
    CHECK(started->action == "Client_Copy");
    CHECK(started->principal == "ada");
    CHECK(started->startedBy.empty());
    CHECK(started->createdAt == rig.now);
    CHECK_FALSE(started->operated);
    CHECK_FALSE(started->startedAt.hasValue());
    CHECK(rig.row(started->id).lane.contains("ada"));
    process.run();

    auto const ended = ada.call(GetJob{started->id});
    REQUIRE(ended);
    CHECK(ended->state == "succeeded");
    CHECK(ended->progress.done == 3);
    CHECK(ended->progress.total == 3);
    CHECK(ended->progress.code == "client.copying");
    CHECK(ended->startedAt == rig.now);
    CHECK(ended->finishedAt == rig.now);
    CHECK(ended->expiresAt.hasValue());
    CHECK_FALSE(ended->error);
    auto const reply = ada.call(GetJobResult{started->id});
    REQUIRE(reply);
    auto const copied = morph::jobs::resultOf<ClientCopy>(*reply);
    static_assert(std::is_same_v<decltype(copied), ClientCopied const>);
    CHECK(copied.rows == 3);
    CHECK(copied.doubled == 6);
    CHECK(copied.by == "ada");
    CHECK(copied.locale == "de");
    CHECK(copied.tenant == "north");
    // A row outlives a token, so no token is in it.
    auto const row = morph::json::write(rig.row(started->id));
    REQUIRE(row);
    CHECK_FALSE(row->contains(RightsAuthorizer::kTokenPrefix));

    auto const sent = ada.call(Start{ClientSend{.name = "x"}});
    REQUIRE(sent);
    process.run();
    auto const mails = ada.call(GetJobResult{sent->id});
    REQUIRE(mails);
    CHECK(morph::jobs::resultOf<ClientSend>(*mails).mails == 1);
    CHECK_THROWS_AS(morph::jobs::resultOf<ClientSend>({.json = "nonsense"}), morph::model::detail::ParseError);
}

TEST_CASE("jobs clients: a start has the shape of its action", "[jobs][clients]") {
    using Traits = ActionTraits<Start<ClientCopy>>;
    using Own = ActionTraits<ClientCopy>;
    CHECK(Traits::typeId() == "Start.Client_Copy");
    ClientCopy const action{.name = "x", .count = 4};
    CHECK(Traits::toJson(Start{action}) == Own::toJson(action));
    CHECK(Traits::fromJson(Own::toJson(action)).action.count == 4);
    CHECK(Traits::payloadSchema() == Own::payloadSchema());
    auto const& started = morph::model::detail::actionDescription<Start<ClientCopy>>();
    auto const& own = morph::model::detail::actionDescription<ClientCopy>();
    CHECK(started.schema == own.schema);
    CHECK(started.required == own.required);
    CHECK(morph::model::ActionValidator<Start<ClientCopy>>::ready(Start{action}));
    CHECK_FALSE(morph::model::ActionValidator<Start<ClientCopy>>::ready(Start{ClientCopy{.count = 0}}));

    // A form is told what a start would make of its fields, as it is of the action's.
    auto const drafted = morph::model::detail::defaultDispatcher().evaluate("morph.Jobs", "Start.Client_Copy",
                                                                            R"({"name":"x","count":5,"doubled":1})");
    CHECK(drafted.ready);
    CHECK(drafted.body.contains(R"("doubled":10)"));
    // A caller's value for a computed field is not taken.
    auto const decoded =
        morph::model::detail::decodeAction<Jobs, Start<ClientCopy>>(R"({"name":"x","count":5,"doubled":1})");
    CHECK(decoded.action.doubled == 10);

    // An action that is not startable has no start.
    CHECK_FALSE(morph::model::detail::defaultDispatcher().registration("morph.Jobs", "Start.Client_Nightly"));
    auto const judged = morph::jobs::detail::judgedAs("morph.Jobs", "Start.Client_Copy");
    CHECK(judged.modelType == "Client_Model");
    CHECK(judged.actionType == "Client_Copy");
    CHECK(morph::jobs::detail::judgedAs("morph.Jobs", "Start.Client_Nightly").actionType == "Start.Client_Nightly");
    CHECK(morph::jobs::detail::judgedAs("Other", "Start.Client_Copy").modelType == "Other");
}

TEST_CASE("jobs clients: a server checks a start in order and stores nothing when it refuses", "[jobs][clients]") {
    Rig rig;
    Process<Remote> process{rig, [](JobsConfig& jobs, auto&) { jobs.maxUnfinishedPerPrincipal = 1; }};
    Client<Remote> ada{process, "ada"};
    rig.hold(JobState::Paused);
    process.authorizer->asked.clear();
    auto const before = rig.all().size();

    // Every check fails; each step below lets one more pass.
    process.authorizer->refused = {"Client_Model/Client_Copy"};
    process.authorizer->allow = false;
    ClientCopy action{.name = "x", .count = 0, .resume = 1};
    CHECK(ada.codeOf(Start{action}) == "unauthorized");
    CHECK(process.authorizer->asked.empty());

    // A start is judged as the action it starts, never as an action of `morph.Jobs`.
    process.authorizer->refused = {"morph.Jobs/Start.Client_Copy"};
    CHECK(ada.codeOf(Start{action}) == "unauthorized");
    REQUIRE(process.authorizer->asked.size() == 1);
    CHECK(process.authorizer->lastPair == "Client_Model/Client_Copy");
    // Asked as before a step: the principal is vouched for, and there is no token.
    CHECK(process.authorizer->asked.front().principal == "ada");
    CHECK(process.authorizer->asked.front().token.empty());
    CHECK(process.authorizer->asked.front().locale == "de");
    CHECK(process.authorizer->asked.front().metadata.at("tenant") == "north");

    process.authorizer->allow = true;
    CHECK(ada.codeOf(Start{action}).contains("Start.Client_Copy"));
    action.count = 1001;
    CHECK(ada.codeOf(Start{action}) == "client.tooLarge");
    action.count = 1000;
    CHECK(ada.codeOf(Start{action}) == "morph.jobs.resumeGiven");
    action.resume.reset();
    CHECK(ada.codeOf(Start{action}) == "morph.jobs.tooMany");
    REQUIRE(ada.args.size() == 1);
    CHECK(ada.args.front().name == "limit");
    CHECK(ada.args.front().value == "1");
    CHECK(rig.all().size() == before);

    // The limit is each principal's own.
    Client<Remote> bob{process, "bob"};
    CHECK(bob.call(Start{action}));
}

TEMPLATE_TEST_CASE("jobs clients: the last start within the limit is stored", "[jobs][clients]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig, [](JobsConfig& jobs, auto&) {
                                  CHECK(jobs.maxUnfinishedPerPrincipal == 20);
                                  jobs.maxUnfinishedPerPrincipal = 3;
                              }};
    Client<TestType> ada{process, "ada"};
    // Whatever is unfinished counts, and nothing else does.
    auto const paused = rig.hold(JobState::Paused);
    rig.hold(JobState::Queued);
    rig.hold(JobState::Paused, "bob");
    rig.hold(JobState::Succeeded);
    rig.hold(JobState::Failed);
    rig.hold(JobState::Cancelled);
    CHECK(ada.call(Start{ClientSend{.name = "third"}}));
    process.run();
    rig.hold(JobState::Running);
    auto const before = rig.all().size();
    CHECK(ada.codeOf(Start{ClientSend{.name = "fourth"}}) == "morph.jobs.tooMany");
    CHECK(rig.all().size() == before);
    rig.rows->remove(paused);
    CHECK(ada.call(Start{ClientSend{.name = "fourth"}}));
}

TEST_CASE("jobs clients: the default authorizers start nothing and operate nothing", "[jobs][clients]") {
    struct Plain : morph::session::IAuthorizer {
        [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                     std::string_view /*actionType*/) const override {
            return true;
        }
    };
    CHECK_FALSE(Plain{}.authorizeJob({}, "Client_Model", "Client_Copy"));
    CHECK_FALSE(Plain{}.operatesJobs({}, "Client_Model", "Client_Copy"));
    CHECK(morph::session::allowAllAuthorizer()->authorizeJob({}, "Client_Model", "Client_Copy"));
    CHECK_FALSE(morph::session::allowAllAuthorizer()->operatesJobs({}, "Client_Model", "Client_Copy"));
}

TEMPLATE_TEST_CASE("jobs clients: a job is its principal's alone", "[jobs][clients]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig};
    Client<TestType> ada{process, "ada"};
    Client<TestType> eve{process, "eve"};
    auto const job = ada.call(Start{ClientSend{.name = "x"}});
    REQUIRE(job);

    auto const strangerIsRefused = [&] {
        CHECK(eve.codeOf(GetJob{job->id}) == "morph.jobs.notFound");
        CHECK(eve.codeOf(GetJobResult{job->id}) == "morph.jobs.notFound");
        CHECK(eve.codeOf(CancelJob{job->id}) == "morph.jobs.notFound");
        CHECK(eve.codeOf(PauseJob{job->id}) == "morph.jobs.notFound");
        CHECK(eve.codeOf(ResumeJob{job->id}) == "morph.jobs.notFound");
        CHECK(eve.codeOf(RetryJob{job->id}) == "morph.jobs.notFound");
        CHECK(eve.codeOf(DismissJob{job->id}) == "morph.jobs.notFound");
        auto const listed = eve.call(ListJobs{});
        REQUIRE(listed);
        CHECK(listed->jobs.empty());
    };
    process.runTo([&] { return rig.row(job->id).state == JobState::Succeeded; });
    strangerIsRefused();
    CHECK(ada.codeOf(GetJob{"job:none"}) == "morph.jobs.notFound");
    // Its owner is no operator.
    CHECK(ada.codeOf(PauseJob{job->id}) == "morph.jobs.operatorOnly");
    CHECK(ada.codeOf(ResumeJob{job->id}) == "morph.jobs.operatorOnly");
    CHECK(ada.codeOf(ListJobs{.all = true}) == "morph.jobs.operatorOnly");
    CHECK(ada.codeOf(CancelJob{job->id}) == "morph.jobs.finished");
    CHECK(ada.codeOf(RetryJob{job->id}) == "morph.jobs.notFailed");
    auto const gone = ada.call(DismissJob{job->id});
    REQUIRE(gone);
    CHECK(gone->state == "succeeded");
    CHECK(ada.codeOf(GetJob{job->id}) == "morph.jobs.notFound");
    CHECK(rig.all().empty());

    // Callers nobody vouches for are one principal.
    Client<TestType> nobody{process, ""};
    Client<TestType> somebody{process, ""};
    auto const shared = nobody.call(Start{ClientSend{.name = "x"}});
    REQUIRE(shared);
    CHECK(somebody.call(GetJob{shared->id}));
    CHECK(ada.codeOf(GetJob{shared->id}) == "morph.jobs.notFound");
}

TEMPLATE_TEST_CASE("jobs clients: a job without a result says so", "[jobs][clients]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig};
    Client<TestType> ada{process, "ada"};
    std::vector<std::string> codes;
    duringStep() = [&] {
        auto const jobId = rig.all().front().id;
        codes.push_back(ada.codeOf(GetJobResult{jobId}));
        codes.push_back(ada.codeOf(DismissJob{jobId}));
        auto const cancelled = ada.call(CancelJob{jobId});
        REQUIRE(cancelled);
        CHECK(cancelled->state == "running");
        CHECK(cancelled->requested == "cancel");
    };
    auto const job = ada.call(Start{ClientCopy{.name = "x", .count = 3}});
    REQUIRE(job);
    process.run();
    CHECK(codes == std::vector<std::string>{"morph.jobs.unfinished", "morph.jobs.unfinished"});
    auto const ended = ada.call(GetJob{job->id});
    REQUIRE(ended);
    CHECK(ended->state == "cancelled");
    CHECK(ended->requested.empty());
    CHECK(ended->progress.done == 1);
    CHECK(ada.codeOf(GetJobResult{job->id}) == "morph.jobs.noResult");
}

TEST_CASE("jobs clients: an operator acts on the jobs of the actions they operate", "[jobs][clients]") {
    Rig rig;
    Process<Remote> process{rig};
    process.authorizer->operators = {"olga:Client_Model/Client_Copy"};
    Client<Remote> ada{process, "ada"};
    Client<Remote> olga{process, "olga"};
    auto const copy = ada.call(Start{ClientCopy{.name = "x", .count = 2}});
    rig.pass(1ms);
    auto const mail = ada.call(Start{ClientSend{.name = "x"}});
    REQUIRE(copy);
    REQUIRE(mail);
    // One module's jobs only.
    CHECK(olga.codeOf(GetJob{mail->id}) == "morph.jobs.notFound");
    CHECK(olga.codeOf(PauseJob{mail->id}) == "morph.jobs.notFound");
    auto const everyones = olga.call(ListJobs{.all = true});
    REQUIRE(everyones);
    CHECK(idsOf(everyones->jobs) == Ids{copy->id});
    CHECK(everyones->jobs.front().operated);
    auto const own = olga.call(ListJobs{});
    REQUIRE(own);
    CHECK(own->jobs.empty());

    Rig second;
    Process<Remote> other{second};
    other.authorizer->operators = {"olga:Client_Model/Client_Copy"};
    Client<Remote> bob{other, "bob"};
    Client<Remote> chief{other, "olga"};
    duringStep() = [&] {
        duringStep() = nullptr;
        auto const jobId = second.all().front().id;
        auto const paused = chief.call(PauseJob{jobId});
        REQUIRE(paused);
        CHECK(paused->operated);
        CHECK(paused->requested == "pause");
    };
    auto const job = bob.call(Start{ClientCopy{.name = "x", .count = 2}});
    REQUIRE(job);
    auto const& jobId = job->id;
    other.run();
    CHECK(second.row(jobId).state == JobState::Paused);
    auto const resumed = chief.call(ResumeJob{jobId});
    REQUIRE(resumed);
    CHECK(resumed->state == "running");
    other.run();
    CHECK(second.row(jobId).state == JobState::Succeeded);
    CHECK(chief.call(GetJobResult{jobId}));
    CHECK(chief.call(DismissJob{jobId}));
}

TEMPLATE_TEST_CASE("jobs clients: jobs are listed by page and state", "[jobs][clients]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig};
    Client<TestType> ada{process, "ada"};
    Ids ids;
    for (int number = 0; number < 5; ++number) {
        rig.pass(1ms);
        ids.insert(ids.begin(), rig.queue<ClientModel>(ClientSend{.name = "x"}));
    }
    rig.queue<ClientModel>(ClientSend{.name = "x"}, "bob");
    process.run();
    rig.pass(1ms);
    auto const failing = rig.rows->find(ids.front());
    REQUIRE(failing);
    auto failed = *failing;
    failed.state = JobState::Failed;
    failed.error = JobError{.code = "x.y", .args = {}, .message = "no"};
    rig.rows->save(failed);

    auto const first = ada.call(ListJobs{.limit = 2});
    REQUIRE(first);
    CHECK(idsOf(first->jobs) == Ids{ids.at(0), ids.at(1)});
    REQUIRE(first->next);
    CHECK(first->next->id == ids.at(1));
    auto const second = ada.call(ListJobs{.before = first->next, .limit = 3});
    REQUIRE(second);
    CHECK(idsOf(second->jobs) == Ids{ids.at(2), ids.at(3), ids.at(4)});
    // Exactly the last ones: no page follows.
    CHECK_FALSE(second->next);

    auto const bad = ada.call(ListJobs{.state = "failed"});
    REQUIRE(bad);
    CHECK(idsOf(bad->jobs) == Ids{ids.at(0)});
    REQUIRE(bad->jobs.front().error);
    CHECK(bad->jobs.front().error->code == "x.y");
    CHECK_FALSE(bad->jobs.front().retryAt.hasValue());
    auto const good = ada.call(ListJobs{.state = "succeeded"});
    REQUIRE(good);
    CHECK(good->jobs.size() == 4);
    CHECK(ada.call(ListJobs{.limit = 1}));
    CHECK(ada.call(ListJobs{.limit = 100}));
    for (auto const& wrong :
         {ListJobs{.limit = 0}, ListJobs{.limit = 101}, ListJobs{.state = "lost"}, ListJobs{.state = ""}}) {
        CHECK(ada.codeOf(wrong).contains("Morph_ListJobs"));
    }
    for (auto const state : {JobState::Queued, JobState::Running, JobState::Paused, JobState::Succeeded,
                             JobState::Failed, JobState::Cancelled}) {
        CHECK(ListJobs{.state = std::string{morph::jobs::stateName(state)}}.validate());
    }
    CHECK(morph::jobs::stateName(static_cast<JobState>(99)).empty());
}

TEMPLATE_TEST_CASE("jobs clients: a failed step that waits says when it is tried again", "[jobs][clients]", Local,
                   Remote) {
    Rig rig;
    Process<TestType> process{rig};
    Client<TestType> ada{process, "ada"};
    duringStep() = [] { throw std::runtime_error{"busy"}; };
    auto const job = ada.call(Start{ClientCopy{.name = "x"}});
    REQUIRE(job);
    process.run();
    auto const waiting = ada.call(GetJob{job->id});
    REQUIRE(waiting);
    CHECK(waiting->state == "running");
    CHECK(waiting->attempt == 1);
    CHECK(waiting->retryAt == DateTime{rig.now.value + 10s});
    CHECK(waiting->error);
}

TEMPLATE_TEST_CASE("jobs clients: a step that may have run is repeated only when someone says so", "[jobs][clients]",
                   Local, Remote) {
    Rig rig;
    Process<TestType> process{rig};
    Client<TestType> ada{process, "ada"};
    int calls = 0;
    duringStep() = [&] {
        ++calls;
        if (calls == 1) {
            throw std::runtime_error{"the mail server hung up"};
        }
    };
    auto const job = ada.call(Start{ClientSend{.name = "x"}});
    REQUIRE(job);
    process.run();
    REQUIRE(rig.row(job->id).mayHaveRun);

    CHECK(ada.codeOf(RetryJob{job->id}) == "morph.jobs.mayRepeat");
    REQUIRE(ada.question);
    CHECK(ada.question->answers == std::vector<std::string>{"repeat", "cancel"});
    CHECK(ada.question->suggested == "cancel");
    REQUIRE(ada.question->args.size() == 1);
    CHECK(ada.question->args.front().value == "Client_Send");
    auto const questionId = ada.question->id;
    CHECK(questionId.contains(job->id));
    process.run();
    CHECK(rig.row(job->id).state == JobState::Failed);

    auto const left = ada.call(RetryJob{job->id}, {{questionId, "cancel"}});
    REQUIRE(left);
    CHECK(left->state == "failed");
    CHECK(left->mayHaveRun);
    process.run();
    CHECK(calls == 1);

    auto const again = ada.call(RetryJob{job->id}, {{questionId, "repeat"}});
    REQUIRE(again);
    CHECK(again->state == "queued");
    process.run();
    CHECK(calls == 2);
    CHECK(rig.row(job->id).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs clients: a retry after a refusal asks nothing", "[jobs][clients]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig};
    Client<TestType> ada{process, "ada"};
    duringStep() = [] {
        duringStep() = nullptr;
        throw morph::model::ActionRefusal{"client.closed", {}, "closed"};
    };
    auto const job = ada.call(Start{ClientSend{.name = "x"}});
    REQUIRE(job);
    process.run();
    REQUIRE(rig.row(job->id).state == JobState::Failed);
    SECTION("it is queued") {
        CHECK(ada.call(RetryJob{job->id}));
        process.run();
        CHECK(rig.row(job->id).state == JobState::Succeeded);
    }
    SECTION("unless the job failed again meanwhile, and may have run") {
        int finds = 0;
        process.store->before = [&](std::string_view call, JobRecord const*) {
            if (call == "find" && ++finds == 2) {
                auto changed = rig.row(job->id);
                changed.mayHaveRun = true;
                rig.rows->save(changed);
            }
        };
        CHECK(ada.codeOf(RetryJob{job->id}) == "morph.jobs.mayRepeat");
        CHECK(rig.row(job->id).state == JobState::Failed);
        process.store->before = nullptr;
    }
}

TEST_CASE("jobs clients: schedules are for operators", "[jobs][clients]") {
    Rig rig;
    Process<Remote> process{
        rig, [](JobsConfig& jobs, auto&) {
            jobs.schedules = {
                morph::jobs::schedule<ClientNightModel>("night", Every{1h}, "system:clock", ClientNightly{}),
                morph::jobs::schedule<ClientModel>("mail", Every{1h}, "system:clock", ClientSend{.name = "x"})};
        }};
    process.authorizer->operators = {"olga:Client_NightModel/Client_Nightly"};
    Client<Remote> ada{process, "ada"};
    Client<Remote> olga{process, "olga"};
    process.run();
    CHECK(ada.codeOf(ListSchedules{}) == "morph.jobs.operatorOnly");
    CHECK(ada.codeOf(RunScheduleNow{"night"}) == "morph.jobs.operatorOnly");
    CHECK(ada.codeOf(PauseSchedule{"night"}) == "morph.jobs.operatorOnly");
    CHECK(ada.codeOf(ResumeSchedule{"night"}) == "morph.jobs.operatorOnly");
    auto const listed = olga.call(ListSchedules{});
    REQUIRE(listed);
    REQUIRE(listed->schedules.size() == 1);
    auto const& night = listed->schedules.front();
    CHECK(night.id == "night");
    CHECK(night.model == "Client_NightModel");
    CHECK(night.action == "Client_Nightly");
    CHECK(night.principal == "system:clock");
    CHECK_FALSE(night.paused);
    CHECK(night.next.hasValue());
    CHECK(olga.codeOf(RunScheduleNow{"mail"}) == "morph.jobs.notFound");
    CHECK(olga.codeOf(PauseSchedule{"mail"}) == "morph.jobs.notFound");
    CHECK(olga.codeOf(ResumeSchedule{"none"}) == "morph.jobs.notFound");

    auto const paused = olga.call(PauseSchedule{"night"});
    REQUIRE(paused);
    CHECK(paused->paused);
    CHECK_FALSE(paused->next.hasValue());
    auto const resumed = olga.call(ResumeSchedule{"night"});
    REQUIRE(resumed);
    CHECK_FALSE(resumed->paused);
    auto const job = olga.call(RunScheduleNow{"night"});
    REQUIRE(job);
    CHECK(job->startedBy == "olga");
    CHECK(job->principal == "system:clock");
    CHECK(job->schedule == "night");
    CHECK(job->operated);
    process.run();
    CHECK(rig.row(job->id).state == JobState::Succeeded);
    CHECK(olga.call(GetJobResult{job->id}));
}

TEST_CASE("jobs clients: a server that runs no jobs starts none", "[jobs][clients]") {
    StepExecutor pool;
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, morph::session::allowAllAuthorizer());
    std::string code;
    {
        morph::bridge::Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), pool};
        std::unique_ptr<morph::bridge::BridgeHandler<Jobs>> jobs;
        pumped(pool, [&] { jobs = std::make_unique<morph::bridge::BridgeHandler<Jobs>>(bridge, &pool); });
        jobs->execute(Start{ClientSend{.name = "x"}}).onError([&](std::exception_ptr const& error) {
            try {
                std::rethrow_exception(error);
            } catch (std::exception const& other) {
                code = other.what();
            }
        });
        pool.runAll();
        pumped(pool, [&] { jobs.reset(); });
    }
    pool.runAll();
    CHECK(code.contains("this server runs no jobs"));
}

TEST_CASE("jobs clients: a start is journaled once, with its caller", "[jobs][clients]") {
    Rig rig;
    morph::testing::InlineExecutor inlined;
    std::shared_ptr<morph::journal::InMemoryActionLog> const log =
        std::make_shared<morph::journal::InMemoryActionLog>(inlined);
    Process<Remote> process{
        rig, [&](auto&, morph::backend::ServerConfig& config) {
            config.logProvider = [&](std::string_view,
                                     std::string_view) -> std::shared_ptr<morph::journal::IActionLog> { return log; };
        }};
    StepExecutor& pool = process.pool;
    morph::wire::Envelope request;
    auto const send = [&](morph::wire::Envelope envelope) {
        std::string reply;
        envelope.callId = 1;
        envelope.session.token = "secret-ada";
        process.server->handle(morph::wire::encode(envelope), [&](std::string text) { reply = std::move(text); });
        pool.runAll();
        return morph::wire::decode(reply);
    };
    request.kind = "register";
    request.typeId = "morph.Jobs";
    request.contextKey = "jobs";
    auto const made = send(request);
    REQUIRE(made.kind == "ok");
    morph::wire::Envelope execute;
    execute.kind = "execute";
    execute.modelId = made.modelId;
    execute.modelType = "morph.Jobs";
    execute.actionType = "Start.Client_Send";
    execute.body = R"({"name":"x"})";
    REQUIRE(send(execute).kind == "ok");
    execute.actionType = "Morph_ListJobs";
    execute.body = "{}";
    REQUIRE(send(execute).kind == "ok");

    std::map<std::string, std::string> principals;
    for (auto const& entry : log->entries()) {
        CHECK(principals.emplace(entry.actionType, entry.principal).second);
    }
    CHECK(principals == std::map<std::string, std::string>{{"Start.Client_Send", "ada"}, {"Client_Send", "ada"}});
}

namespace {

/// Whether @p done holds within five seconds: for what a timer brings.
bool waitFor(std::function<bool()> const& done) {
    auto const deadline = std::chrono::steady_clock::now() + 5s;
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

/// Negotiates events on the connection it is asked on, as the UI service's `ui-hello` does.
struct HelloService final : morph::backend::IEnvelopeService {
    [[nodiscard]] bool serves(std::string_view kind) const override { return kind == "jobs-hello"; }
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

/// A connection that watches every job and schedule.
struct Watcher {
    Watcher(Process<Remote>& process, std::string const& principal) : cid{process.server->openConnection()} {
        process.server->setConnectionWriter(
            cid, {.write = [this](std::string frame) { frames.push_back(std::move(frame)); },
                  .backlog = [] { return std::size_t{0}; }});
        for (auto const* kind : {"jobs-hello", "watch"}) {
            morph::wire::Envelope request;
            request.kind = kind;
            request.callId = 1;
            request.session.token = std::string{RightsAuthorizer::kTokenPrefix} + principal;
            request.body = R"({"records":["Morph_Job","Morph_Schedule"],"instances":[]})";
            std::string reply;
            process.server->handle(
                morph::wire::encode(request), [&](std::string text) { reply = std::move(text); }, cid);
            process.pool.runAll();
            REQUIRE(morph::wire::decode(reply).kind == "ok");
        }
    }
    [[nodiscard]] bool heard(std::string const& text) const {
        return std::ranges::any_of(
            frames, [&](std::string const& frame) { return morph::wire::decode(frame).body.contains(text); });
    }
    morph::backend::ConnectionId cid;
    std::vector<std::string> frames;
};

/// Counts what a server tells of each record.
struct Counter final : morph::effects::IChangeObserver {
    void changed(morph::effects::Changes const& changes) override {
        for (auto const& change : changes.records) {
            ++told[change.record];
        }
    }
    void bind(morph::effects::AnnounceSink /*sink*/) override {}
    std::map<std::string, int> told;
};

}  // namespace

TEST_CASE("jobs clients: only those who may see a job are told that it changed", "[jobs][clients]") {
    Rig rig;
    Process<Remote> process{rig, [](JobsConfig& jobs, morph::backend::ServerConfig& config) {
                                config.services.push_back(std::make_shared<HelloService>());
                                config.coalesceWindow = 0ms;
                                jobs.schedules = {morph::jobs::schedule<ClientNightModel>(
                                    "night", Every{1h}, "system:clock", ClientNightly{})};
                            }};
    process.authorizer->operators = {"olga:Client_Model/Client_Send", "nils:Client_NightModel/Client_Nightly"};
    Client<Remote> ada{process, "ada"};
    Watcher const owner{process, "ada"};
    Watcher const stranger{process, "eve"};
    Watcher const chief{process, "olga"};
    Watcher const nights{process, "nils"};
    auto const job = ada.call(Start{ClientSend{.name = "x"}});
    REQUIRE(job);
    process.run();
    REQUIRE(waitFor([&] {
        process.pool.runAll();
        return owner.heard(job->id) && chief.heard(job->id);
    }));
    CHECK(stranger.frames.empty());
    CHECK_FALSE(nights.heard(job->id));

    // A schedule has no owner to tell.
    rig.pass(1h);
    process.run();
    REQUIRE(waitFor([&] {
        process.pool.runAll();
        return nights.heard("night");
    }));
    CHECK(stranger.frames.empty());
    CHECK_FALSE(owner.heard("night"));
    CHECK_FALSE(chief.heard("night"));
}

TEST_CASE("jobs clients: an authorizer that throws gives no rights and stops nothing", "[jobs][clients]") {
    Rig rig;
    Process<Remote> process{rig, [](JobsConfig&, morph::backend::ServerConfig& config) {
                                config.services.push_back(std::make_shared<HelloService>());
                                config.coalesceWindow = 0ms;
                            }};
    Client<Remote> ada{process, "ada"};
    Watcher const owner{process, "ada"};
    Watcher const stranger{process, "eve"};
    process.authorizer->operatesThrows = true;
    auto const jobId = rig.queue<ClientModel>(ClientSend{.name = "x"});
    process.run();
    CHECK(rig.row(jobId).state == JobState::Succeeded);
    REQUIRE(waitFor([&] {
        process.pool.runAll();
        return owner.heard(jobId);
    }));
    CHECK(stranger.frames.empty());
    // A client is told no more than that the server failed.
    CHECK_FALSE(ada.call(GetJob{jobId}));
    CHECK_FALSE(ada.code.contains("the rights are unavailable"));
    // The watch is still there.
    process.authorizer->operatesThrows = false;
    process.authorizer->operators = {"eve:Client_Model/Client_Send"};
    rig.queue<ClientModel>(ClientSend{.name = "x"});
    process.run();
    CHECK(waitFor([&] {
        process.pool.runAll();
        return !stranger.frames.empty();
    }));
}

TEST_CASE("jobs clients: progress is told at most every half second, and a new state at once", "[jobs][clients]") {
    Rig rig;
    Process<Remote> process{rig};
    auto const counter = std::make_shared<Counter>();
    process.server->attach(counter);
    int steps = 0;
    int queuedAndBegun = 0;
    int atTheTenth = 0;
    int afterTheWait = 0;
    duringStep() = [&] {
        ++steps;
        if (steps == 1) {
            process.pool.runAll();
            queuedAndBegun = counter->told["Morph_Job"];
        } else if (steps == 10) {
            process.pool.runAll();
            atTheTenth = counter->told["Morph_Job"];
            // The last of what was held back is told once the half second is over.
            REQUIRE(waitFor([&] {
                process.pool.runAll();
                return counter->told["Morph_Job"] > atTheTenth;
            }));
            afterTheWait = counter->told["Morph_Job"];
        }
    };
    Client<Remote> ada{process, "ada"};
    auto const job = ada.call(Start{ClientCopy{.name = "x", .count = 10}});
    REQUIRE(job);
    process.run();
    CHECK(rig.row(job->id).state == JobState::Succeeded);
    CHECK(queuedAndBegun == 2);
    CHECK(atTheTenth == 2);
    CHECK(afterTheWait == 3);
    CHECK(counter->told["Morph_Job"] == 4);

    REQUIRE(ada.call(DismissJob{job->id}));
    process.pool.runAll();
    CHECK(counter->told["Morph_Job"] == 5);
}

TEST_CASE("jobs clients: a local backend tells its bridge", "[jobs][clients]") {
    Rig rig;
    Process<Local> process{rig};
    std::vector<morph::wire::EventBody> events;
    process.local->setEventHandler([&](morph::wire::EventBody event) { events.push_back(std::move(event)); },
                                   &process.pool);
    auto const jobId = rig.queue<ClientModel>(ClientSend{.name = "x"});
    process.run();
    CHECK(std::ranges::any_of(events, [&](morph::wire::EventBody const& event) {
        return event.payload.str.contains("Morph_Job") && event.payload.str.contains(jobId);
    }));
}

TEST_CASE("jobs clients: a limit of no unfinished job is refused", "[jobs][clients]") {
    CHECK_THROWS_AS(
        (JobsConfig{.store = std::make_shared<MemoryJobStore>(), .maxUnfinishedPerPrincipal = 0}.validate()),
        std::invalid_argument);
    CHECK_NOTHROW(
        (JobsConfig{.store = std::make_shared<MemoryJobStore>(), .maxUnfinishedPerPrincipal = 1}.validate()));
}
