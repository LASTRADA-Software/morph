// SPDX-License-Identifier: Apache-2.0
#include "lims/billing/models/billing_run_model.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <Lightweight/SqlTransaction.hpp>
#include <algorithm>
#include <cstdint>
#include <morph/jobs/job.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "lims/billing/authorization/billing_authorization.hpp"
#include "lims/billing/core/fault_hook.hpp"
#include "lims/billing/db/billing_entity.hpp"
#include "lims/billing/db/billing_store.hpp"
#include "lims/billing/models/price_list_model.hpp"
#include "lims/org/core/calendar.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/core/model_support.hpp"
#include "lims/org/db/job_store.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims {

namespace {

using ::morph::math::DecimalPlaces;
using ::morph::math::Rational;

constexpr int kItemPending = 0;
constexpr int kItemDone = 1;
constexpr int kItemFailed = 2;
constexpr int kMaxRunState = static_cast<int>(BillingRunState::FinishedWithFailures);
/// @brief The longest error text an item stores.
constexpr std::size_t kMaxErrorLength = 255;

/// @brief A number of items as a count.
[[nodiscard]] Count countOf(std::size_t items) {
    return Count{Rational{static_cast<std::int64_t>(items), DecimalPlaces{0}}};
}

/// @brief How many items @p count is.
[[nodiscard]] std::int64_t itemsIn(Count const& count) { return (*count).numerator / (*count).denominator; }

/// @brief The pending items of run @p runId, by id.
[[nodiscard]] std::vector<db::BillingRunItemRecord> pendingItems(Lightweight::DataMapper& mapper, std::int64_t runId) {
    auto items = mapper.Query<db::BillingRunItemRecord>()
                     .Where(::Lightweight::FieldNameOf<&db::BillingRunItemRecord::runId>, "=", runId)
                     .Where(::Lightweight::FieldNameOf<&db::BillingRunItemRecord::state>, "=", kItemPending)
                     .All();
    std::ranges::sort(items, {}, [](db::BillingRunItemRecord const& item) { return item.id.Value(); });
    return items;
}

/// @brief The run @p runId as a view, with its progress counted from its items.
/// @throws NotFound if it does not exist.
/// @throws ValidationError if the row stores a state outside its enumeration.
[[nodiscard]] BillingRunView runView(Lightweight::DataMapper& mapper, std::int64_t runId) {
    auto const runs = mapper.Query<db::BillingRunRecord>()
                          .Where(::Lightweight::FieldNameOf<&db::BillingRunRecord::id>, "=", runId)
                          .All();
    if (runs.empty()) {
        throw NotFound{"billing run " + std::to_string(runId) + " does not exist"};
    }
    auto const& row = runs.front();
    int const state = row.state.Value();
    if (state < 0 || state > kMaxRunState) {
        throw ValidationError{"billing run " + std::to_string(runId) + " stores a state outside its range"};
    }
    auto const items = mapper.Query<db::BillingRunItemRecord>()
                           .Where(::Lightweight::FieldNameOf<&db::BillingRunItemRecord::runId>, "=", runId)
                           .All();
    auto const done = static_cast<std::size_t>(std::ranges::count_if(
        items, [](db::BillingRunItemRecord const& item) { return item.state.Value() == kItemDone; }));
    // The error of the failed item with the highest id, which is the one the run met last.
    std::size_t failed = 0;
    std::string lastError;
    std::int64_t lastFailed = -1;
    for (auto const& item : items) {
        if (item.state.Value() != kItemFailed) {
            continue;
        }
        ++failed;
        if (auto const itemId = static_cast<std::int64_t>(item.id.Value());
            itemId > lastFailed && item.error.Value()) {
            lastFailed = itemId;
            lastError = std::string{item.error.Value()->ToStringView()};
        }
    }
    return BillingRunView{
        .id = BillingRunId{runId},
        .company = CompanyId{row.companyId.Value()},
        .label = std::string{row.label.Value().ToStringView()},
        .state = static_cast<BillingRunState>(state),
        .total = countOf(items.size()),
        .done = countOf(done),
        .failed = countOf(failed),
        .lastError = std::move(lastError),
        .startedAt = timestampFromMillis(row.startedAt.Value()),
        .startedBy = std::string{row.startedBy.Value().ToStringView()},
    };
}

/// @brief The runs of @p company for the month @p label.
[[nodiscard]] std::vector<db::BillingRunRecord> runsOf(Lightweight::DataMapper& mapper, CompanyId company,
                                                       std::string const& label) {
    return mapper.Query<db::BillingRunRecord>()
        .Where(::Lightweight::FieldNameOf<&db::BillingRunRecord::companyId>, "=", *company)
        .Where(::Lightweight::FieldNameOf<&db::BillingRunRecord::label>, "=", label)
        .All();
}

/// @brief Starts @p company's run for the month of now, in the caller's transaction: the run, and one pending item per
///        client and site with unbilled lines.
/// @return The run's id.
/// @throws Conflict if the company already ran this month.
[[nodiscard]] std::int64_t startRun(Lightweight::DataMapper& mapper, CompanyId company, std::string const& author) {
    std::string const label = monthLabel(calendarMonthOf(::morph::ladder::now()));
    if (!runsOf(mapper, company, label).empty()) {
        throw Conflict{"company " + std::to_string(*company) + " already ran " + label};
    }
    std::set<std::pair<std::int64_t, std::int64_t>> pairs;
    for (auto const& line : mapper.Query<db::BillableLineRecord>()
                                .Where(::Lightweight::FieldNameOf<&db::BillableLineRecord::companyId>, "=", *company)
                                .Where(::Lightweight::FieldNameOf<&db::BillableLineRecord::state>, "=",
                                       static_cast<int>(BillableLineState::Unbilled))
                                .All()) {
        pairs.emplace(line.clientId.Value(), line.siteId.Value());
    }
    db::BillingRunRecord run;
    run.companyId = *company;
    run.label = Lightweight::SqlAnsiString<7>{label};
    // A run with nothing to draft has nothing left to do, so it never reads as running.
    run.state = static_cast<int>(pairs.empty() ? BillingRunState::Finished : BillingRunState::Running);
    run.startedAt = nowMillis();
    run.startedBy = Lightweight::SqlAnsiString<64>{author};
    faultPoint("run.beforeStartWrite", mapper.Connection());
    try {
        mapper.Create(run);
    } catch (std::exception const&) {
        // Another start slipped in between the lookup above and this write, and the unique index refused this one.
        // Anything else is not a lost race and propagates.
        if (!runsOf(mapper, company, label).empty()) {
            throw Conflict{"company " + std::to_string(*company) + " already ran " + label};
        }
        throw;
    }
    auto const runId = static_cast<std::int64_t>(run.id.Value());
    for (auto const& [client, site] : pairs) {
        db::BillingRunItemRecord item;
        item.runId = runId;
        item.clientId = client;
        item.siteId = site;
        item.state = kItemPending;
        mapper.Create(item);
    }
    return runId;
}

/// @brief Queues the job that drafts run @p runId as @p principal, in the caller's transaction; nothing when the run
///        has such a job.
void queueDrafting(Lightweight::DataMapper& mapper, std::int64_t runId, std::string const& principal) {
    static_cast<void>(insertJob(mapper, ::morph::jobs::prepare<BillingRunModel>(
                                            DraftBillingRun{.runId = BillingRunId{runId}, .resume = std::nullopt},
                                            {.principal = principal,
                                             .dedupKey = "billing-run:" + std::to_string(runId),
                                             .readyAt = ::morph::ladder::now()})));
}

/// @brief Starts @p company's run and queues its job, in one transaction.
/// @return The run as it starts.
[[nodiscard]] BillingRunView startAndQueue(Lightweight::DataMapper& mapper, CompanyId company,
                                           std::string const& principal) {
    Lightweight::SqlTransaction sqlTxn{mapper.Connection(), Lightweight::SqlTransactionMode::ROLLBACK};
    std::int64_t const runId = startRun(mapper, company, principal);
    auto run = runView(mapper, runId);
    if (run.state == BillingRunState::Running) {
        queueDrafting(mapper, runId, principal);
    }
    sqlTxn.Commit();
    return run;
}

/// @brief Marks @p item failed with @p reason, if it is still pending.
void failItem(Lightweight::DataMapper& mapper, db::BillingRunItemRecord const& item, std::string reason) {
    reason.resize(std::min(reason.size(), kMaxErrorLength));
    auto query = mapper.Connection().Query(db::BillingRunItemRecord::TableName).Update();
    query.Set("state", kItemFailed).Set("error", reason);
    (void)query.Where("id", "=", static_cast<std::int64_t>(item.id.Value())).Where("state", "=", kItemPending);
    Lightweight::SqlStatement statement{mapper.Connection()};
    static_cast<void>(statement.ExecuteDirect(query.ToSql()));
}

/// @brief Drafts @p item's invoice and marks the item done, in one transaction.
///
/// The invoice and the item's being done are one fact: a run resumed after a failure here drafts the item again from
/// scratch, and one resumed after the commit skips it. The item is claimed by a conditional update that requires it
/// still pending, so two drafters of one run cannot both finish an item and the second one's invoice rolls back.
///
/// A refusal by the domain (a currency mismatch, a total that does not fit) rolls the draft back and marks the item
/// failed with the refusal's text, so one poison item neither repeats for ever nor holds up the items after it. Any
/// other exception, such as a database failure or a server stopping, is not the item's fault and propagates with the
/// item still pending, for a later attempt to judge.
/// @throws std::runtime_error if another draft took the item or its lines meanwhile.
void draftItem(Lightweight::DataMapper& mapper, db::BillingRunItemRecord const& item, CompanyId company,
               std::string const& author) {
    try {
        Lightweight::SqlTransaction sqlTxn{mapper.Connection(), Lightweight::SqlTransactionMode::ROLLBACK};
        auto const invoice =
            draftInvoice(mapper, company, SiteId{item.siteId.Value()}, ClientId{item.clientId.Value()}, author);
        faultPoint("run.beforeItemDone", mapper.Connection());
        auto query = mapper.Connection().Query(db::BillingRunItemRecord::TableName).Update();
        query.Set("state", kItemDone);
        if (invoice.has_value()) {
            query.Set("invoice_id", *invoice);
        }
        (void)query.Where("id", "=", static_cast<std::int64_t>(item.id.Value())).Where("state", "=", kItemPending);
        Lightweight::SqlStatement statement{mapper.Connection()};
        if (statement.ExecuteDirect(query.ToSql()).NumRowsAffected() != 1U) {
            throw Conflict{"billing run item " + std::to_string(item.id.Value()) + " was drafted meanwhile"};
        }
        sqlTxn.Commit();
    } catch (Conflict const& taken) {
        // The transaction rolled back with the unwinding, so the item is exactly as it was: pending. Not passed on as
        // the refusal it is, which would end the job: judged again, the item is drafted or has nothing left to draft.
        throw std::runtime_error{taken.what()};
    } catch (LimsError const& refusal) {
        // Rolled back likewise; the failure is recorded outside the draft's transaction, which is gone.
        failItem(mapper, item, refusal.what());
    }
}

/// @brief Ends run @p runId, whose items are all settled: Finished when every item is done, FinishedWithFailures when
///        any failed.
///
/// The caller has read the run in the same call and no action deletes one, so it exists.
void finishRun(Lightweight::DataMapper& mapper, std::int64_t runId) {
    auto const failed = !mapper.Query<db::BillingRunItemRecord>()
                             .Where(::Lightweight::FieldNameOf<&db::BillingRunItemRecord::runId>, "=", runId)
                             .Where(::Lightweight::FieldNameOf<&db::BillingRunItemRecord::state>, "=", kItemFailed)
                             .All()
                             .empty();
    auto runs = mapper.Query<db::BillingRunRecord>()
                    .Where(::Lightweight::FieldNameOf<&db::BillingRunRecord::id>, "=", runId)
                    .All();
    runs.front().state = static_cast<int>(failed ? BillingRunState::FinishedWithFailures : BillingRunState::Finished);
    mapper.Update(runs.front());
}

/// @brief Every company whose billing day has come in the month of @p now and that has no run for the month.
[[nodiscard]] std::vector<CompanyId> dueCompanies(Lightweight::DataMapper& mapper,
                                                  ::morph::time::Timestamp const& now) {
    std::string const label = monthLabel(calendarMonthOf(now));
    std::int64_t const today = dayOfMonth(now);
    std::vector<CompanyId> due;
    for (auto const& settings : mapper.Query<db::BillingSettingsRecord>().All()) {
        if (settings.billingDay.Value() > today) {
            continue;
        }
        auto const company = settings.companyId.Value();
        if (runsOf(mapper, CompanyId{company}, label).empty()) {
            due.emplace_back(company);
        }
    }
    std::ranges::sort(due, {}, [](CompanyId company) { return *company; });
    return due;
}

/// @brief Every run @p principal started that is still drafting, by id.
[[nodiscard]] std::vector<std::int64_t> unfinishedRunsOf(Lightweight::DataMapper& mapper,
                                                         std::string const& principal) {
    std::vector<std::int64_t> runs;
    for (auto const& run : mapper.Query<db::BillingRunRecord>()
                               .Where(::Lightweight::FieldNameOf<&db::BillingRunRecord::state>, "=",
                                      static_cast<int>(BillingRunState::Running))
                               .Where(::Lightweight::FieldNameOf<&db::BillingRunRecord::startedBy>, "=", principal)
                               .All()) {
        runs.push_back(static_cast<std::int64_t>(run.id.Value()));
    }
    std::ranges::sort(runs);
    return runs;
}

/// @brief Whether @p principal holds @p role at @p company.
[[nodiscard]] bool holdsAt(std::string const& principal, LimsRole role, CompanyId company) {
    return std::ranges::contains(OrgModel::rolesIn(principal, Scope{company}), role);
}

}  // namespace

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
BillingRunView BillingRunModel::execute(const StartBillingRun& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"StartBillingRun: a company is required"};
    }
    if (!PriceListModel::settingsOf(action.company).has_value()) {
        throw NotFound{"StartBillingRun: company " + std::to_string(*action.company) + " has no billing settings"};
    }
    Lightweight::DataMapper mapper;
    return startAndQueue(mapper, action.company, currentPrincipal());
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
::morph::jobs::Step<BillingRunView, BillingRunItemId> BillingRunModel::execute(const DraftBillingRun& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"DraftBillingRun: a run is required"};
    }
    Lightweight::DataMapper mapper;
    auto run = runView(mapper, *action.runId);
    std::string const principal = currentPrincipal();
    if (!holdsAt(principal, LimsRole::BillingClerk, run.company) &&
        !holdsAt(principal, LimsRole::Service, run.company)) {
        throw Forbidden{"DraftBillingRun: '" + principal +
                        "' holds neither the billing clerk nor the service role where this applies"};
    }
    auto const pending = pendingItems(mapper, *action.runId);
    if (!pending.empty()) {
        draftItem(mapper, pending.front(), run.company, principal);
    } else if (run.state == BillingRunState::Running) {
        finishRun(mapper, *action.runId);
    }
    run = runView(mapper, *action.runId);
    auto const total = itemsIn(run.total);
    ::morph::jobs::Step<BillingRunView, BillingRunItemId> step{
        .progress = {.done = itemsIn(run.done) + itemsIn(run.failed), .total = total}};
    if (pending.empty()) {
        step.result = std::move(run);
    } else {
        step.next = BillingRunItemId{static_cast<std::int64_t>(pending.front().id.Value())};
    }
    return step;
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
StartDueBillingRunsResult BillingRunModel::execute(const StartDueBillingRuns& /*action*/) {
    requirePrincipal();
    requireServicePrincipal("StartDueBillingRuns");
    std::string const principal = currentPrincipal();
    Lightweight::DataMapper mapper;
    for (std::int64_t const runId : unfinishedRunsOf(mapper, principal)) {
        queueDrafting(mapper, runId, principal);
    }
    StartDueBillingRunsResult result;
    // The schedule acts only where its principal holds the service role, so the role assignments say what it may do.
    for (CompanyId const company : dueCompanies(mapper, ::morph::ladder::now())) {
        if (!holdsAt(principal, LimsRole::Service, company)) {
            continue;
        }
        try {
            result.runs.push_back(startAndQueue(mapper, company, principal));
        } catch (Conflict const&) {
            // A clerk started this company's run since it was read as due: the run is there, and the others go on.
            continue;
        }
    }
    return result;
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
ListBillingRunsResult BillingRunModel::execute(const ListBillingRuns& action) {
    if (!action.validate()) {
        throw ValidationError{"ListBillingRuns: a company is required"};
    }
    ListBillingRunsResult result;
    auto const companies = OrgModel::visibleCompanies(currentPrincipal());
    if (std::ranges::find(companies, action.company) == companies.end()) {
        return result;
    }
    Lightweight::DataMapper mapper;
    auto const rows = mapper.Query<db::BillingRunRecord>()
                          .Where(::Lightweight::FieldNameOf<&db::BillingRunRecord::companyId>, "=", *action.company)
                          .All();
    for (auto const& row : rows) {
        result.runs.emplace_back(runView(mapper, static_cast<std::int64_t>(row.id.Value())));
    }
    std::ranges::sort(result.runs, {}, [](BillingRunView const& run) { return *run.id; });
    return result;
}

}  // namespace lims

// The registrars are compiled here, once, rather than in every translation unit that includes the header.
// The registration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_REGISTER_MODEL_SOURCE(lims::BillingRunModel)
BRIDGE_REGISTER_ACTION_SOURCE(lims::BillingRunModel, lims::StartBillingRun)
BRIDGE_REGISTER_ACTION_SOURCE(lims::BillingRunModel, lims::DraftBillingRun)
BRIDGE_REGISTER_ACTION_SOURCE(lims::BillingRunModel, lims::StartDueBillingRuns)
BRIDGE_REGISTER_ACTION_SOURCE(lims::BillingRunModel, lims::ListBillingRuns)
// NOLINTEND(misc-const-correctness)
