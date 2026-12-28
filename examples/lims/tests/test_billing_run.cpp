// SPDX-License-Identifier: Apache-2.0
//
// Hypothesis 4, first instance: the billing schedule starts the run on its day and once, a job drafts it item by item
// so its progress is seen, and a run interrupted mid-way goes on after a restart without drafting any invoice twice.

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlError.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <morph/core/action_guard.hpp>
#include <morph/jobs/job_store.hpp>
#include <morph/jobs/jobs_config.hpp>
#include <morph/session/session_auth.hpp>
#include <morph/testing/job_store_conformance.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "billing_test_support.hpp"
#include "clock.hpp"
#include "lims/app/billing_schedule.hpp"
#include "lims/app/lims_authorizer.hpp"
#include "lims/app/service_principals.hpp"
#include "lims/billing/core/fault_hook.hpp"
#include "lims/billing/db/billing_entity.hpp"
#include "lims/billing/models/billing_run_model.hpp"
#include "lims/billing/models/invoice_model.hpp"
#include "lims/org/db/job_store.hpp"
#include "testkit/backend_rig.hpp"
#include "testkit/pump.hpp"

using lims::test::ScopedPrincipal;
using morph::ladder::ScopedClockOverride;
using morph::ladder::testkit::awaitQt;
using morph::ladder::testkit::Mode;
using morph::ladder::testkit::pumpUntil;
using morph::math::DecimalPlaces;
using morph::math::Rational;

namespace {

/// @brief Clears the fault hook when the case ends, however it ends.
struct FaultHookGuard {
    FaultHookGuard() = default;
    FaultHookGuard(FaultHookGuard const&) = delete;
    FaultHookGuard& operator=(FaultHookGuard const&) = delete;
    FaultHookGuard(FaultHookGuard&&) = delete;
    FaultHookGuard& operator=(FaultHookGuard&&) = delete;
    ~FaultHookGuard() { lims::setFaultHook({}); }
};

/// @brief Billing settings for @p company with billing day 25, set by @p supervisor.
void settingsFor(lims::CompanyId company, std::string const& supervisor = "sam") {
    if (supervisor == "sam") {
        lims::test::grant("sam", lims::LimsRole::Supervisor);
    }
    ScopedPrincipal const sam{supervisor};
    lims::PriceListModel{}.execute(lims::SetBillingSettings{
        .company = company,
        .receivableAccount = "1200",
        .revenueAccount = "4000",
        .taxAccount = "2200",
        .roundingAccount = "6900",
        .taxRate = lims::Rate{Rational{morph::math::Numerator{19}, morph::math::Denominator{100}, DecimalPlaces{6}}},
        .approvalHours = lims::Count{Rational{48, DecimalPlaces{0}}},
        .billingDay = lims::Count{Rational{25, DecimalPlaces{0}}},
    });
}

/// @brief Three clients, each with one published, billable result at the seeded site; billing settings with billing
///        day 25; the schedule principal holding the service role at the seeded company. The lines are relayed.
/// @return The three clients' samples, in the order they were made.
std::vector<lims::test::LabSample> threeClientsToBill() {
    settingsFor(lims::test::seededCompany());
    std::vector<lims::test::LabSample> labs;
    for (std::string const reference : {"A-1", "B-1", "C-1"}) {
        labs.push_back(lims::test::publishedSample(reference));
        if (labs.size() == 1U) {
            // The first call also makes the one price list, which prices every client.
            lims::test::billingFor(labs.back().client);
            continue;
        }
        ScopedPrincipal const bea{"bea"};
        lims::PriceListModel{}.execute(lims::RegisterBillingClient{
            .client = labs.back().client,
            .company = lims::test::seededCompany(),
            .name = "Client " + reference,
            .currency = lims::CurrencyCode::EUR,
        });
    }
    lims::test::relayLabEvents();
    lims::test::grantService(std::string{lims::app::kSchedulePrincipal});
    return labs;
}

/// @brief The server's jobs as the server process configures them, asked for more often.
[[nodiscard]] morph::jobs::JobsConfig frequentJobs() {
    auto config = lims::app::jobsConfig();
    config.pollInterval = std::chrono::milliseconds{10};
    return config;
}

/// @brief A server of the case's own, running the server's jobs.
struct JobServer {
    morph::ladder::testkit::BackendRig rig{Mode::Socket, 0, lims::test::limsAuthorizer(lims::test::kServiceSecret),
                                           morph::qt::QtWebSocketServerConfig{}, frequentJobs()};
};

/// @brief The stored jobs of the action @p action, the newest first.
[[nodiscard]] std::vector<morph::jobs::JobRecord> jobsOf(std::string const& action) {
    return lims::SqlJobStore{}.list(
        {.kinds = std::vector<morph::jobs::JobKind>{{.modelType = "BillingRunModel", .actionType = action}}});
}

/// @brief Whether @p count jobs of @p action have succeeded.
[[nodiscard]] bool succeeded(std::string const& action, std::size_t count) {
    return static_cast<std::size_t>(std::ranges::count(jobsOf(action), morph::jobs::JobState::Succeeded,
                                                       &morph::jobs::JobRecord::state)) == count;
}

/// @brief A whole count.
[[nodiscard]] Rational whole(std::int64_t value) { return Rational{value, DecimalPlaces{0}}; }

/// @brief The seeded company's runs, as bea sees them.
[[nodiscard]] std::vector<lims::BillingRunView> runs() {
    ScopedPrincipal const bea{"bea"};
    return lims::BillingRunModel{}.execute(lims::ListBillingRuns{.company = lims::test::seededCompany()}).runs;
}

/// @brief How many invoices each client has.
[[nodiscard]] std::map<std::int64_t, int> invoicesPerClient() {
    ScopedPrincipal const bea{"bea"};
    std::map<std::int64_t, int> counts;
    for (auto const& invoice :
         lims::InvoiceModel{}.execute(lims::ListInvoices{.company = lims::test::seededCompany()}).invoices) {
        ++counts[*invoice.client];
    }
    return counts;
}

/// @brief Each done item's invoice id by client id; empty for an item done with no invoice.
[[nodiscard]] std::map<std::int64_t, std::optional<std::int64_t>> doneItemInvoices() {
    Lightweight::DataMapper mapper;
    std::map<std::int64_t, std::optional<std::int64_t>> result;
    for (auto const& item : mapper.Query<lims::db::BillingRunItemRecord>().All()) {
        if (item.state.Value() == 1) {
            result[item.clientId.Value()] = item.invoiceId.Value();
        }
    }
    return result;
}

/// @brief The client each invoice belongs to, by invoice id.
[[nodiscard]] std::map<std::int64_t, std::int64_t> clientOfInvoice() {
    ScopedPrincipal const bea{"bea"};
    std::map<std::int64_t, std::int64_t> result;
    for (auto const& invoice :
         lims::InvoiceModel{}.execute(lims::ListInvoices{.company = lims::test::seededCompany()}).invoices) {
        result[*invoice.id] = *invoice.client;
    }
    return result;
}

/// @brief Runs @p sql on the fixture's database.
void execute(std::string const& sql) {
    Lightweight::SqlStatement statement;
    static_cast<void>(statement.ExecuteDirect(sql));
}

}  // namespace

// Mutation: let dueCompanies ignore the billing day (the first day's start already starts the run). Mutation: let it
// ignore an existing run for the month (the last day's start meets the Conflict of a run it read as due, and the hook
// counts a second start).
TEST_CASE("Hypothesis 4: the billing run starts on its day of the month, once", "[lims][billing][run][h4]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    FaultHookGuard const guard;
    std::atomic<int> starts{0};
    lims::setFaultHook([&starts](std::string_view point, Lightweight::SqlConnection&) {
        if (point == "run.beforeStartWrite") {
            ++starts;
        }
    });
    // Declared after the clock: the server's threads read it until they end.
    ScopedClockOverride const before{lims::test::at(2026, 11, 23)};
    JobServer const server;
    REQUIRE(pumpUntil([] { return lims::SqlJobStore{}.schedules().size() == 1U; }));
    CHECK(lims::SqlJobStore{}.schedules().front().id == "lims.billing");
    {
        ScopedClockOverride const clock{lims::test::at(2026, 11, 24)};
        REQUIRE(pumpUntil([] { return succeeded("StartDueBillingRuns", 1); }));
        CHECK(runs().empty());
    }
    {
        ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
        REQUIRE(pumpUntil([] { return succeeded("DraftBillingRun", 1); }));
        REQUIRE(runs().size() == 1U);
        CHECK(runs().front().label == "2026-11");
        CHECK(runs().front().state == lims::BillingRunState::Finished);
        CHECK(runs().front().startedBy == lims::app::kSchedulePrincipal);
        CHECK(jobsOf("DraftBillingRun").front().principal == lims::app::kSchedulePrincipal);
    }
    ScopedClockOverride const later{lims::test::at(2026, 11, 26)};
    // The first day's job is still kept.
    REQUIRE(pumpUntil([] { return succeeded("StartDueBillingRuns", 3); }));
    CHECK(starts == 1);
    CHECK(runs().size() == 1U);
    CHECK(invoicesPerClient().size() == 3U);
}

// Mutation: draft every pending item in one step (the first step answers 3 done, and the watcher hears one change
// instead of three).
TEST_CASE("billing run: each step drafts one item, and a watching clerk sees the progress change",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    morph::ladder::testkit::BackendRig rig{Mode::Socket, 1, lims::test::limsAuthorizer(lims::test::kServiceSecret)};
    morph::session::TokenIssuer const issuer{std::string{lims::test::kServiceSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(lims::test::signedAs(issuer, "bea"));
    auto client = rig.client<lims::BillingRunModel>(0);
    auto const run = awaitQt(client.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}));
    auto const watcher = rig.connect();
    REQUIRE(watcher->watch({"Billing_Run"}, lims::test::signedAs(issuer, "bea")).kind == "ok");
    std::size_t heard = 0;
    lims::DraftBillingRun draft{.runId = run.id, .resume = std::nullopt};
    for (std::int64_t done = 1; done <= 3; ++done) {
        CAPTURE(done);
        auto const step = awaitQt(client.execute(draft));
        CHECK(step.progress.done == done);
        CHECK(step.progress.total == 3);
        CHECK_FALSE(step.result.has_value());
        REQUIRE(step.next.has_value());
        CHECK(step.next != draft.resume);
        draft.resume = step.next;
        CHECK(morph::ladder::testkit::ServerConnection::eventually(
            [&] { return watcher->changes().size() > heard && watcher->heardOf("Billing_Run"); }));
        heard = watcher->changes().size();
    }
    auto const last = awaitQt(client.execute(draft));
    CHECK_FALSE(last.next.has_value());
    REQUIRE(last.result.has_value());
    CHECK(last.result.value_or(lims::BillingRunView{}).state == lims::BillingRunState::Finished);
}

// Mutation: leave out the existing-run check in startRun (the second start fails on the unique index instead of with
// Conflict). Mutation: leave out queueDrafting from the start (no job is stored).
TEST_CASE("billing run: a clerk's start queues a job of the clerk's, which the server drafts the run with",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 20)};
    {
        ScopedPrincipal const bea{"bea"};
        lims::BillingRunModel model;
        auto const run = model.execute(lims::StartBillingRun{.company = lims::test::seededCompany()});
        CHECK(*run.total == whole(3));
        CHECK(*run.done == whole(0));
        CHECK_THROWS_AS(
            ::morph::model::executeChecked(model, lims::StartBillingRun{.company = lims::test::seededCompany()}),
            lims::Conflict);
    }
    auto const queued = jobsOf("DraftBillingRun");
    REQUIRE(queued.size() == 1U);
    CHECK(queued.front().principal == "bea");
    CHECK(queued.front().state == morph::jobs::JobState::Queued);

    JobServer const server;
    REQUIRE(pumpUntil([] { return succeeded("DraftBillingRun", 1); }));
    CHECK(jobsOf("DraftBillingRun").front().progress.done == 3);
    REQUIRE(runs().size() == 1U);
    CHECK(runs().front().state == lims::BillingRunState::Finished);
    CHECK(runs().front().startedBy == "bea");
}

// Mutation: queue the job after the start's transaction has committed (the run is there without a job).
TEST_CASE("billing run: a start whose job cannot be stored starts nothing", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    {
        lims::test::FailingStatements const failing{"jobs", "INSERT", "injected: disk full"};
        ScopedPrincipal const bea{"bea"};
        CHECK_THROWS_AS(lims::BillingRunModel{}.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}),
                        Lightweight::SqlException);
    }
    CHECK(runs().empty());
}

// Mutation: drop requireServicePrincipal from StartDueBillingRuns (bea's call starts the run).
TEST_CASE("billing run: only the server's own principal starts what is due", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    lims::test::grantService("bea");
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    ScopedPrincipal const bea{"bea"};
    CHECK_THROWS_WITH(lims::BillingRunModel{}.execute(lims::StartDueBillingRuns{}),
                      Catch::Matchers::ContainsSubstring("only the server's own clients"));
    CHECK(runs().empty());
}

// Mutation: leave the service role out of StartDueBillingRuns (it also starts Osaka's run, whose service role the
// schedule principal does not hold).
TEST_CASE("billing run: the schedule acts only for companies where its principal holds the service role",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    lims::CompanyId osaka;
    {
        ScopedPrincipal const sam{"sam"};
        osaka = lims::OrgModel{}
                    .execute(lims::CreateCompany{
                        .name = "Osaka branch",
                        .baseCurrency = lims::CurrencyCode::JPY,
                        .fiscalYearStart = lims::Month::April,
                    })
                    .id;
        lims::OrgModel{}.execute(
            lims::AssignRole{.principal = "dave", .role = lims::LimsRole::Supervisor, .company = osaka, .site = {}});
    }
    settingsFor(osaka, "dave");
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    auto const startDue = [] {
        ScopedPrincipal const schedule{std::string{lims::app::kSchedulePrincipal}};
        return lims::BillingRunModel{}.execute(lims::StartDueBillingRuns{}).runs;
    };
    auto const osakaRuns = [&] {
        ScopedPrincipal const dave{"dave"};
        return lims::BillingRunModel{}.execute(lims::ListBillingRuns{.company = osaka}).runs;
    };
    auto const started = startDue();
    REQUIRE(started.size() == 1U);
    CHECK(started.front().company == lims::test::seededCompany());
    CHECK(osakaRuns().empty());
    {
        ScopedPrincipal const sam{"sam"};
        lims::OrgModel{}.execute(lims::AssignRole{
            .principal = std::string{lims::app::kSchedulePrincipal},
            .role = lims::LimsRole::Service,
            .company = osaka,
            .site = {},
        });
    }
    static_cast<void>(startDue());
    // Osaka has nothing to bill, so its run is finished as it starts.
    REQUIRE(osakaRuns().size() == 1U);
    CHECK(osakaRuns().front().state == lims::BillingRunState::Finished);
}

// Hypothesis 4. Mutation: draft an item outside the transaction that marks it done (the interrupted item's invoice
// stays committed while the item stays pending, so two clients have an invoice after the failure instead of one).
// Mutation: commit the draft before marking the item done, in a second transaction (the failure at
// run.beforeItemDone leaves the invoice committed and the item pending; the resumed item is then done with no
// invoice, which the invoice-id assertion catches). Mutation: let a step take every item instead of the pending ones
// (the resumed job makes three draft attempts instead of two).
TEST_CASE("Hypothesis 4: a run interrupted mid-way resumes and drafts each client's invoice once",
          "[lims][billing][run][h4]") {
    auto const interruptedAt = GENERATE(std::string_view{"run.afterInvoice"}, std::string_view{"run.beforeItemDone"});
    CAPTURE(interruptedAt);
    lims::test::LabFixture const fixture;
    auto const labs = threeClientsToBill();
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    FaultHookGuard const guard;
    std::atomic<int> drafted{0};
    lims::setFaultHook([&drafted, interruptedAt](std::string_view point, Lightweight::SqlConnection&) {
        if (point == interruptedAt && ++drafted == 2) {
            throw std::runtime_error{"server stopped during the billing run"};
        }
    });
    {
        ScopedPrincipal const schedule{std::string{lims::app::kSchedulePrincipal}};
        static_cast<void>(lims::BillingRunModel{}.execute(lims::StartDueBillingRuns{}));
    }
    {
        JobServer const server;
        // The failed step waits for a clock that stands still.
        REQUIRE(pumpUntil([&drafted] {
            auto const jobs = jobsOf("DraftBillingRun");
            return drafted == 2 && jobs.size() == 1U && jobs.front().readyAt > morph::ladder::now();
        }));
    }
    REQUIRE(runs().size() == 1U);
    CHECK(runs().front().state == lims::BillingRunState::Running);
    CHECK(*runs().front().done == whole(1));
    CHECK(invoicesPerClient().size() == 1U);

    // The restart: a new server finds the job, and the run goes on where it stood. The hook now only counts the items
    // that are drafted: the done item is not walked again.
    std::atomic<int> attempts{0};
    lims::setFaultHook([&attempts](std::string_view point, Lightweight::SqlConnection&) {
        if (point == "run.beforeItemDone") {
            ++attempts;
        }
    });
    ScopedClockOverride const later{lims::test::at(2026, 11, 25, 10)};
    JobServer const restarted;
    REQUIRE(pumpUntil([] { return succeeded("DraftBillingRun", 1); }));
    CHECK(attempts == 2);
    REQUIRE(runs().size() == 1U);
    CHECK(runs().front().state == lims::BillingRunState::Finished);
    CHECK(*runs().front().done == whole(3));
    auto const perClient = invoicesPerClient();
    CHECK(perClient.size() == 3U);
    for (auto const& [client, count] : perClient) {
        CAPTURE(client);
        CHECK(count == 1);
    }
    // The cursor's own work: every done item names the invoice of its own client.
    auto const items = doneItemInvoices();
    auto const owners = clientOfInvoice();
    REQUIRE(items.size() == 3U);
    for (auto const& lab : labs) {
        CAPTURE(*lab.client);
        REQUIRE(items.contains(*lab.client));
        auto const invoice = items.at(*lab.client);
        REQUIRE(invoice.has_value());
        std::int64_t const invoiceId = invoice.has_value() ? *invoice : 0;
        REQUIRE(owners.contains(invoiceId));
        CHECK(owners.at(invoiceId) == *lab.client);
    }
}

// Mutation: catch only std::bad_alloc in draftItem's refusal handler, so a domain refusal escapes (the job fails at
// the poison item and the run stays unfinished).
TEST_CASE("billing run: an item the domain refuses fails alone, is shown on the run, and holds nothing else up",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    FaultHookGuard const guard;
    std::atomic<int> drafted{0};
    lims::setFaultHook([&drafted](std::string_view point, Lightweight::SqlConnection&) {
        if (point == "run.afterInvoice" && ++drafted == 1) {
            throw lims::ValidationError{"client 1 bills in another currency"};
        }
    });
    {
        ScopedPrincipal const schedule{std::string{lims::app::kSchedulePrincipal}};
        static_cast<void>(lims::BillingRunModel{}.execute(lims::StartDueBillingRuns{}));
    }
    JobServer const server;
    REQUIRE(pumpUntil([] { return succeeded("DraftBillingRun", 1); }));
    CHECK(jobsOf("DraftBillingRun").front().progress.done == 3);
    REQUIRE(runs().size() == 1U);
    auto const run = runs().front();
    CHECK(run.state == lims::BillingRunState::FinishedWithFailures);
    CHECK(*run.total == whole(3));
    CHECK(*run.done == whole(2));
    CHECK(*run.failed == whole(1));
    CHECK_THAT(run.lastError, Catch::Matchers::ContainsSubstring("another currency"));
    CHECK(invoicesPerClient().size() == 2U);
}

// Mutation: leave out the unique-violation mapping in startRun (the start fails with the database's own error
// instead of Conflict).
TEST_CASE("billing run: a start that loses a race on the unique index is a Conflict", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    // Another start's row appears between this one's lookup and its write. SQLite would make the other writer wait, so
    // the row is written on this start's own connection, and rolls back with the refused start.
    FaultHookGuard const guard;
    lims::setFaultHook([](std::string_view point, Lightweight::SqlConnection& connection) {
        if (point == "run.beforeStartWrite") {
            lims::setFaultHook({});
            Lightweight::SqlStatement statement{connection};
            static_cast<void>(statement.ExecuteDirect(
                "INSERT INTO billing_runs (company_id, label, state, started_at, started_by) VALUES (" +
                std::to_string(*lims::test::seededCompany()) + ", '2026-11', 0, 0, 'racer')"));
        }
    });
    ScopedPrincipal const bea{"bea"};
    CHECK_THROWS_AS(lims::BillingRunModel{}.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}),
                    lims::Conflict);
    CHECK(runs().empty());
}

// Mutation: let the Conflict of one company end StartDueBillingRuns (Osaka's run is not started).
TEST_CASE("billing run: a company whose run a clerk starts first does not hold up the others",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    lims::CompanyId osaka;
    {
        ScopedPrincipal const sam{"sam"};
        osaka = lims::OrgModel{}.execute(lims::CreateCompany{.name = "Osaka branch"}).id;
        lims::OrgModel{}.execute(
            lims::AssignRole{.principal = "dave", .role = lims::LimsRole::Supervisor, .company = osaka, .site = {}});
        lims::OrgModel{}.execute(lims::AssignRole{.principal = std::string{lims::app::kSchedulePrincipal},
                                                  .role = lims::LimsRole::Service,
                                                  .company = osaka,
                                                  .site = {}});
    }
    settingsFor(osaka, "dave");
    FaultHookGuard const guard;
    lims::setFaultHook([](std::string_view point, Lightweight::SqlConnection& connection) {
        if (point == "run.beforeStartWrite") {
            lims::setFaultHook({});
            Lightweight::SqlStatement statement{connection};
            static_cast<void>(statement.ExecuteDirect(
                "INSERT INTO billing_runs (company_id, label, state, started_at, started_by) VALUES (" +
                std::to_string(*lims::test::seededCompany()) + ", '2026-11', 0, 0, 'racer')"));
        }
    });
    ScopedPrincipal const schedule{std::string{lims::app::kSchedulePrincipal}};
    auto const started = lims::BillingRunModel{}.execute(lims::StartDueBillingRuns{}).runs;
    REQUIRE(started.size() == 1U);
    CHECK(started.front().company == osaka);
}

// Mutation: leave out the loop over unfinishedRunsOf (no second job is queued). Mutation: queue without a dedupKey
// (the second start queues a third job).
TEST_CASE("billing run: a run whose job is gone gets a new one from the next start, and only then",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    ScopedPrincipal const schedule{std::string{lims::app::kSchedulePrincipal}};
    lims::BillingRunModel model;
    static_cast<void>(model.execute(lims::StartDueBillingRuns{}));
    auto const first = jobsOf("DraftBillingRun");
    REQUIRE(first.size() == 1U);
    lims::SqlJobStore{}.remove(first.front().id);
    static_cast<void>(model.execute(lims::StartDueBillingRuns{}));
    static_cast<void>(model.execute(lims::StartDueBillingRuns{}));
    auto const second = jobsOf("DraftBillingRun");
    REQUIRE(second.size() == 1U);
    CHECK(second.front().id != first.front().id);
    CHECK(second.front().payload == first.front().payload);
}

// Mutation: leave the run of an empty start Running (the run reads Running, 0 of 0). Mutation: queue a job for it.
TEST_CASE("billing run: a run with nothing to draft is finished when it starts", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    lims::CompanyId osaka;
    {
        ScopedPrincipal const sam{"sam"};
        osaka = lims::OrgModel{}.execute(lims::CreateCompany{.name = "Osaka branch"}).id;
        lims::OrgModel{}.execute(
            lims::AssignRole{.principal = "dave", .role = lims::LimsRole::Supervisor, .company = osaka, .site = {}});
        lims::OrgModel{}.execute(
            lims::AssignRole{.principal = "dave", .role = lims::LimsRole::BillingClerk, .company = osaka, .site = {}});
    }
    settingsFor(osaka, "dave");
    ScopedPrincipal const dave{"dave"};
    auto const run = lims::BillingRunModel{}.execute(lims::StartBillingRun{.company = osaka});
    CHECK(*run.total == whole(0));
    CHECK(run.state == lims::BillingRunState::Finished);
    CHECK(jobsOf("DraftBillingRun").empty());
}

// Mutation: drop the `state = pending` condition from the item's update (the second section's trigger no longer
// refuses the claim, and the invoice commits). Mutation: let draftItem return after a lost claim, or pass the Conflict
// on (the call answers, or throws a refusal, which would end the job).
TEST_CASE("billing run: an item another draft took stays pending, and a later attempt judges it",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    auto const labs = threeClientsToBill();
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    std::int64_t const last = *labs.back().client;
    ScopedPrincipal const bea{"bea"};
    lims::BillingRunModel model;
    auto const run = model.execute(lims::StartBillingRun{.company = lims::test::seededCompany()});
    lims::DraftBillingRun const draft{.runId = run.id, .resume = std::nullopt};
    static_cast<void>(model.execute(draft));
    static_cast<void>(model.execute(draft));
    SECTION("its lines were invoiced between the read and the claim") {
        execute("CREATE TRIGGER other_draft AFTER INSERT ON billing_invoices WHEN NEW.client_id = " +
                std::to_string(last) +
                " BEGIN UPDATE billing_lines SET state = 2, invoice_id = 999 WHERE client_id = " +
                std::to_string(last) + " AND state = 0; END");
    }
    SECTION("the item itself was finished by another drafter") {
        execute("CREATE TRIGGER other_drafter AFTER INSERT ON billing_invoices WHEN NEW.client_id = " +
                std::to_string(last) +
                " BEGIN UPDATE billing_run_items SET state = 1 WHERE client_id = " + std::to_string(last) + "; END");
    }
    try {
        static_cast<void>(model.execute(draft));
        FAIL_CHECK("the lost claim was not reported");
    } catch (lims::LimsError const& refusal) {
        FAIL_CHECK("a refusal ends the job: " << refusal.what());
    } catch (std::runtime_error const& taken) {
        CHECK_FALSE(std::string{taken.what()}.empty());
    }
    CHECK(*runs().front().done == whole(2));
    CHECK(runs().front().state == lims::BillingRunState::Running);
    CHECK(invoicesPerClient().size() == 2U);
    CHECK_FALSE(invoicesPerClient().contains(last));

    execute("DROP TRIGGER IF EXISTS other_draft");
    execute("DROP TRIGGER IF EXISTS other_drafter");
    static_cast<void>(model.execute(draft));
    auto const finished = model.execute(draft).result.value_or(lims::BillingRunView{});
    CHECK(finished.state == lims::BillingRunState::Finished);
    CHECK(*finished.done == whole(3));
    CHECK(invoicesPerClient().size() == 3U);
}

/// @brief Drafts run @p runId to its end, step by step, as the current principal.
/// @return The finished run.
[[nodiscard]] static lims::BillingRunView drafted(lims::BillingRunModel& model, lims::BillingRunId runId) {
    lims::DraftBillingRun draft{.runId = runId, .resume = std::nullopt};
    for (int step = 0; step < 100; ++step) {
        auto const after = model.execute(draft);
        if (after.result) {
            return *after.result;
        }
        draft.resume = after.next;
    }
    throw std::runtime_error{"the run does not end"};
}

// Mutation: leave the item pending when draftInvoice answers no invoice (the run never finishes, 2 of 3).
TEST_CASE("billing run: an item whose lines were invoiced since the run started is done without an invoice",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    auto const labs = threeClientsToBill();
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    ScopedPrincipal const bea{"bea"};
    lims::BillingRunModel model;
    auto run = model.execute(lims::StartBillingRun{.company = lims::test::seededCompany()});
    execute("UPDATE billing_lines SET state = 2, invoice_id = 999 WHERE client_id = " +
            std::to_string(*labs.front().client));
    run = drafted(model, run.id);
    CHECK(run.state == lims::BillingRunState::Finished);
    CHECK(*run.done == whole(3));
    CHECK(invoicesPerClient().size() == 2U);
}

// Mutation: leave the role check out of DraftBillingRun's handler (an analyst at the company drafts the run).
// Mutation: ask it for the billing clerk alone (the service principal is refused).
TEST_CASE("billing run: a run is drafted by a clerk or a service principal at its company", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    lims::BillingRunModel model;
    lims::BillingRunId runId;
    {
        ScopedPrincipal const bea{"bea"};
        runId = model.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}).id;
        CHECK_THROWS_AS(model.execute(lims::StartBillingRun{}), lims::ValidationError);
        CHECK_THROWS_AS(::morph::model::executeChecked(
                            model, lims::DraftBillingRun{.runId = lims::BillingRunId{9999}, .resume = std::nullopt}),
                        lims::Forbidden);
    }
    lims::DraftBillingRun const draft{.runId = runId, .resume = std::nullopt};
    lims::test::grant("anna", lims::LimsRole::Analyst);
    {
        ScopedPrincipal const anna{"anna"};
        CHECK_THROWS_WITH(::morph::model::executeChecked(model, draft),
                          Catch::Matchers::ContainsSubstring("neither the billing clerk nor the service role"));
    }
    CHECK(*runs().front().done == whole(0));
    for (std::string const principal : {std::string{"bea"}, std::string{lims::app::kSchedulePrincipal}}) {
        CAPTURE(principal);
        ScopedPrincipal const drafter{principal};
        CHECK_NOTHROW(::morph::model::executeChecked(model, draft));
    }
    CHECK(*runs().front().done == whole(2));
}

// Mutation: answer true from LimsAuthorizer::authorizeJob (the job goes on, and drafts). Mutation: leave authorizeJob
// out (the default refuses every job, and the first case of this file fails).
TEST_CASE("billing run: a job stops once its principal holds no role", "[lims][billing][run][authorization]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    auto store = std::make_shared<lims::SqlJobStore>();
    lims::BillingRunId runId;
    {
        ScopedPrincipal const bea{"bea"};
        runId = lims::BillingRunModel{}.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}).id;
    }
    auto job = jobsOf("DraftBillingRun").front();
    job.principal = "zoe";
    store->save(job);
    JobServer const server;
    REQUIRE(pumpUntil([] { return jobsOf("DraftBillingRun").front().state == morph::jobs::JobState::Failed; }));
    CHECK(jobsOf("DraftBillingRun").front().error.value_or(morph::jobs::JobError{}).code == "morph.jobs.unauthorized");
    CHECK(*runs().front().done == whole(0));
}

// The application's store keeps the rules the server's jobs rely on.
TEST_CASE("the job store in the database is one", "[lims][jobs][store]") {
    lims::test::LabFixture const fixture;
    auto const broken = morph::testing::jobStoreConformance([] {
        execute("DELETE FROM jobs");
        execute("DELETE FROM job_schedules");
        return std::make_shared<lims::SqlJobStore>();
    });
    for (std::string const& rule : broken) {
        FAIL_CHECK(rule);
    }
}

// Mutation: read a row that is not JSON as an empty one.
TEST_CASE("the job store refuses a row it cannot read", "[lims][jobs][store]") {
    lims::test::LabFixture const fixture;
    lims::SqlJobStore store;
    morph::jobs::JobRecord job;
    job.id = "job:1";
    job.principal = "bea";
    job.createdAt = morph::ladder::now();
    job.readyAt = job.createdAt;
    static_cast<void>(store.insert(job));
    execute("UPDATE jobs SET record = 'x'");
    CHECK_THROWS_WITH(store.find("job:1"), Catch::Matchers::ContainsSubstring("a row cannot be read"));
}

// Mutation: let a company without billing settings start a run (the NotFound check fails).
TEST_CASE("billing run: a company without settings cannot start one, and only a clerk there may start one",
          "[lims][billing][run][authorization]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    lims::CompanyId osaka;
    {
        ScopedPrincipal const sam{"sam"};
        osaka = lims::OrgModel{}.execute(lims::CreateCompany{.name = "Osaka branch"}).id;
        lims::OrgModel{}.execute(
            lims::AssignRole{.principal = "dave", .role = lims::LimsRole::BillingClerk, .company = osaka, .site = {}});
    }
    {
        ScopedPrincipal const dave{"dave"};
        lims::BillingRunModel daves;
        CHECK_THROWS_AS(::morph::model::executeChecked(daves, lims::StartBillingRun{.company = osaka}),
                        lims::NotFound);
        CHECK_THROWS_AS(
            ::morph::model::executeChecked(daves, lims::StartBillingRun{.company = lims::test::seededCompany()}),
            lims::Forbidden);
    }
    lims::BillingRunId seeded;
    {
        ScopedPrincipal const bea{"bea"};
        seeded = lims::BillingRunModel{}.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}).id;
    }
    ScopedPrincipal const dave{"dave"};
    lims::BillingRunModel daves;
    CHECK_THROWS_AS(
        ::morph::model::executeChecked(daves, lims::DraftBillingRun{.runId = seeded, .resume = std::nullopt}),
        lims::Forbidden);
    CHECK(lims::BillingRunModel{}.execute(lims::ListBillingRuns{.company = lims::test::seededCompany()}).runs.empty());
}

// Mutation: make ListBillingRuns answer no runs (every case that lists runs fails; one dereferences the empty list
// and crashes).
TEST_CASE("BillingRunModel over the full backend-mode matrix: a run is started, drafted and listed",
          "[lims][billing][matrix]") {
    auto const mode = GENERATE(Mode::Local, Mode::LocalSingleThread, Mode::Socket);
    CAPTURE(mode);
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    morph::session::TokenIssuer const issuer{std::string{lims::test::kServiceSecret}, morph::session::hmacSha256};
    morph::ladder::testkit::BackendRig rig{mode, 1, lims::test::limsAuthorizer(lims::test::kServiceSecret)};
    auto client = rig.client<lims::BillingRunModel>(0);
    lims::BillingRunId runId;
    std::string const starter = GENERATE(as<std::string>{}, "bea", std::string{lims::app::kSchedulePrincipal});
    CAPTURE(starter);
    rig.bridge(0).setDefaultSession(lims::test::signedAs(issuer, starter));
    if (starter == "bea") {
        auto const started = awaitQt(client.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}));
        CHECK(*started.total == whole(3));
        CHECK(*started.done == whole(0));
        runId = started.id;
    } else {
        auto const started = awaitQt(client.execute(lims::StartDueBillingRuns{})).runs;
        REQUIRE(started.size() == 1U);
        runId = started.front().id;
    }
    lims::DraftBillingRun draft{.runId = runId, .resume = std::nullopt};
    for (std::int64_t done = 1; done <= 3; ++done) {
        auto const step = awaitQt(client.execute(draft));
        CHECK(step.progress.done == done);
        draft.resume = step.next;
    }
    auto const finished = awaitQt(client.execute(draft)).result.value_or(lims::BillingRunView{});
    CHECK(finished.state == lims::BillingRunState::Finished);
    CHECK(*finished.done == whole(3));
    rig.bridge(0).setDefaultSession(lims::test::signedAs(issuer, "bea"));
    auto const listed = awaitQt(client.execute(lims::ListBillingRuns{.company = lims::test::seededCompany()})).runs;
    REQUIRE(listed.size() == 1U);
    CHECK(listed.front().id == runId);
    CHECK(listed.front().label == "2026-11");
}

// Mutation: delete validate() from DraftBillingRun or ListBillingRuns.
TEST_CASE("billing run: a request naming no run or company is refused by the handler", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    ScopedPrincipal const bea{"bea"};
    lims::BillingRunModel model;
    CHECK_THROWS_AS(model.execute(lims::DraftBillingRun{}), lims::ValidationError);
    CHECK_THROWS_AS(model.execute(lims::ListBillingRuns{}), lims::ValidationError);
}

// Mutation: delete the run lookup from DraftBillingRun (an item is looked for in a run that is not there).
TEST_CASE("billing run: drafting a run that is not there is refused by the handler", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    ScopedPrincipal const bea{"bea"};
    lims::BillingRunModel model;
    CHECK_THROWS_AS(model.execute(lims::DraftBillingRun{.runId = lims::BillingRunId{9999}, .resume = std::nullopt}),
                    lims::NotFound);
}

// Mutation: drop the range check from a run's read (a stored state outside its enumeration is cast to one), or let a
// start whose write fails for a reason other than the lost race answer success.
TEST_CASE("billing run: a run that stores a state out of range is refused on read, and a failed start surfaces",
          "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    ScopedPrincipal const bea{"bea"};
    lims::BillingRunModel model;
    SECTION("a state out of range") {
        static_cast<void>(model.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}));
        execute("UPDATE billing_runs SET state = 9");
        CHECK_THROWS_AS(model.execute(lims::ListBillingRuns{.company = lims::test::seededCompany()}),
                        lims::ValidationError);
    }
    SECTION("a write that fails without a run for the month surfaces as itself") {
        lims::test::FailingStatements const failing{"billing_runs", "INSERT", "injected: disk full"};
        CHECK_THROWS_AS(model.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}),
                        Lightweight::SqlException);
    }
}

// Mutation: drop the run lookup from the view a start answers with (a run removed before its view is read is
// answered as an empty run).
TEST_CASE("billing run: a run removed before its view is read is refused", "[lims][billing][run]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(threeClientsToBill());
    ScopedClockOverride const clock{lims::test::at(2026, 11, 25)};
    ScopedPrincipal const bea{"bea"};
    lims::test::ScopedTrigger const vanishing{"AFTER INSERT ON billing_runs",
                                              "DELETE FROM billing_runs WHERE id = NEW.id;"};
    CHECK_THROWS_AS(lims::BillingRunModel{}.execute(lims::StartBillingRun{.company = lims::test::seededCompany()}),
                    lims::NotFound);
}
