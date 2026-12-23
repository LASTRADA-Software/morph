// SPDX-License-Identifier: Apache-2.0
#include "lims/billing/models/invoice_model.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlTransaction.hpp>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <morph/offline/apply_once.hpp>
#include <morph/offline/replay_ledger.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lims/billing/authorization/billing_authorization.hpp"
#include "lims/billing/db/billing_entity.hpp"
#include "lims/billing/db/billing_store.hpp"
#include "lims/billing/db/consumed_events.hpp"
#include "lims/billing/models/price_list_model.hpp"
#include "lims/org/core/calendar.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/core/model_support.hpp"
#include "lims/org/db/write_transaction.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims {

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- scope/opId, not interchangeable
std::optional<std::string> ConsumedEvents::doLookup(std::string_view scope, std::string_view opId) const {
    auto const rows = _mapper.Query<db::ConsumedEventRecord>()
                          .Where(::Lightweight::FieldNameOf<&db::ConsumedEventRecord::scope>, "=", std::string{scope})
                          .Where(::Lightweight::FieldNameOf<&db::ConsumedEventRecord::eventId>, "=", std::string{opId})
                          .All();
    if (rows.empty()) {
        return std::nullopt;
    }
    return std::string{rows.front().line.Value().ToStringView()};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- scope/opId, not interchangeable
::morph::offline::RecordOutcome ConsumedEvents::doRecord(std::string_view scope, std::string_view opId,
                                                         std::string payload) {
    auto insert = _mapper.Connection().Query(db::ConsumedEventRecord::TableName).Insert();
    insert.Set("scope", std::string{scope}).Set("event_id", std::string{opId}).Set("line", payload);
    return insertUnlessPresent(_mapper.Connection(), insert.ToSql())
               ? ::morph::offline::RecordOutcome::Recorded
               : ::morph::offline::RecordOutcome::AlreadyRecorded;
}

namespace {

/// @brief The scope billing's consumed events are recorded in.
constexpr std::string_view kLineEvents = "billing.lines";

/// @brief Whether the caller can see @p company.
/// @param company The company.
/// @return `true` when it is one of the caller's visible companies.
[[nodiscard]] bool isVisible(CompanyId company) {
    auto const companies = OrgModel::visibleCompanies(currentPrincipal());
    return std::ranges::find(companies, company) != companies.end();
}

/// @brief The line @p lineId.
/// @param mapper The mapper to read through.
/// @param lineId The line's id.
/// @return Its view.
/// @throws NotFound if there is no such line.
[[nodiscard]] BillableLineView lineView(Lightweight::DataMapper& mapper, std::int64_t lineId) {
    auto const rows = mapper.Query<db::BillableLineRecord>()
                          .Where(::Lightweight::FieldNameOf<&db::BillableLineRecord::id>, "=", lineId)
                          .All();
    if (rows.empty()) {
        throw NotFound{"billable line " + std::to_string(lineId) + " does not exist"};
    }
    return billableLineView(rows.front());
}

/// @brief The line an earlier delivery of @p eventId made.
/// @param eventId The event's id.
/// @return Its view, or nothing when no delivery of the event has committed.
[[nodiscard]] std::optional<BillableLineView> lineOfEvent(std::string const& eventId) {
    // A read of its own, outside the write's transaction: a read inside it would hold a lock that blocks a
    // concurrent writer's commit.
    Lightweight::DataMapper mapper;
    ConsumedEvents const consumed{mapper};
    auto const line = consumed.lookup(kLineEvents, eventId);
    if (!line.has_value()) {
        return std::nullopt;
    }
    return lineView(mapper, std::stoll(*line));
}

/// @brief Writes the line of @p action and records its event id, in @p transaction.
/// @param transaction The write's transaction, which `applyOnce` commits or rolls back.
/// @param action The event.
/// @param company The company that bills it.
/// @return The line, and whether this call recorded the event or a concurrent delivery had.
/// @throws Lightweight::SqlException if the write fails.
[[nodiscard]] ::morph::offline::GuardedWrite<BillableLineView> writeLine(WriteTransaction& transaction,
                                                                         RecordBillableLine const& action,
                                                                         CompanyId company) {
    // Read on a connection of its own before this transaction's first statement, so it waits on no lock of ours.
    auto const price = PriceListModel::priceOn(company, action.client, action.analysis, action.publishedAt);
    auto& mapper = transaction.mapper;
    db::BillableLineRecord row;
    row.companyId = *company;
    row.siteId = *action.site;
    row.clientId = *action.client;
    row.sampleId = *action.sample;
    row.resultId = *action.result;
    row.analysisId = *action.analysis;
    row.publishedAt = millisOf(action.publishedAt);
    row.eventId = Lightweight::SqlAnsiString<128>{action.eventId};
    if (price.has_value()) {
        row.state = static_cast<int>(BillableLineState::Unbilled);
        row.amountNum = (*price->amount).numerator;
        row.amountDen = (*price->amount).denominator;
        row.currency = static_cast<int>(price->currency);
    } else {
        row.state = static_cast<int>(BillableLineState::Unpriced);
    }
    mapper.Create(row);
    ConsumedEvents consumed{mapper};
    return {
        .outcome = consumed.record(kLineEvents, action.eventId, std::to_string(row.id.Value())),
        .result = billableLineView(row),
    };
}

}  // namespace

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
BillableLineView InvoiceModel::execute(const RecordBillableLine& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"RecordBillableLine: event '" + action.eventId +
                              "' does not name everything a line needs"};
    }
    requireServicePrincipal("RecordBillableLine");
    auto const site = OrgModel::findSite(action.site);
    if (!site.has_value()) {
        throw NotFound{"RecordBillableLine: site " + std::to_string(*action.site) + " does not exist"};
    }
    return storeLine(action, site->companyId, {});
}

BillableLineView InvoiceModel::storeLine(RecordBillableLine const& action, CompanyId company,
                                         std::function<void()> const& betweenLookupAndWrite) {
    return ::morph::offline::applyOnce(
        [&] { return lineOfEvent(action.eventId); },
        [&] {
            if (betweenLookupAndWrite) {
                betweenLookupAndWrite();
            }
            return WriteTransaction{};
        },
        [&](WriteTransaction& transaction) { return writeLine(transaction, action, company); });
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
ListBillableLinesResult InvoiceModel::execute(const ListBillableLines& action) {
    ListBillableLinesResult result;
    auto const companies = OrgModel::visibleCompanies(currentPrincipal());
    Lightweight::DataMapper mapper;
    for (auto const& row : mapper.Query<db::BillableLineRecord>().All()) {
        auto const view = billableLineView(row);
        if (std::ranges::find(companies, view.company) == companies.end() ||
            (action.company.hasValue() && view.company != action.company) ||
            (action.client.hasValue() && view.client != action.client) ||
            (action.sample.hasValue() && view.sample != action.sample)) {
            continue;
        }
        result.lines.push_back(view);
    }
    std::ranges::sort(result.lines, {}, [](BillableLineView const& line) { return *line.id; });
    return result;
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
InvoiceView InvoiceModel::execute(const CreateInvoice& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"CreateInvoice: a company, a site and a client are required"};
    }
    if (!OrgModel::findCompany(action.company).has_value()) {
        throw NotFound{"CreateInvoice: company " + std::to_string(*action.company) + " does not exist"};
    }
    auto const site = OrgModel::findSite(action.site);
    if (!site.has_value()) {
        throw NotFound{"CreateInvoice: site " + std::to_string(*action.site) + " does not exist"};
    }
    if (site->companyId != action.company) {
        throw ValidationError{"CreateInvoice: site " + std::to_string(*action.site) + " is not a site of company " +
                              std::to_string(*action.company)};
    }
    Lightweight::DataMapper mapper;
    Lightweight::SqlTransaction sqlTxn{mapper.Connection(), Lightweight::SqlTransactionMode::ROLLBACK};
    auto const invoice = draftInvoice(mapper, action.company, action.site, action.client, currentPrincipal());
    if (!invoice.has_value()) {
        throw Conflict{"CreateInvoice: client " + std::to_string(*action.client) + " has no unbilled lines at site " +
                       std::to_string(*action.site)};
    }
    sqlTxn.Commit();
    return invoiceView(mapper, *invoice);
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
InvoiceView InvoiceModel::execute(const GetInvoice& action) {
    if (!action.validate()) {
        throw ValidationError{"GetInvoice: an invoice is required"};
    }
    Lightweight::DataMapper mapper;
    auto const view = invoiceView(mapper, *action.invoiceId);
    if (!isVisible(view.company)) {
        throw NotFound{"GetInvoice: invoice " + std::to_string(*action.invoiceId) + " does not exist"};
    }
    return view;
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
InvoiceLeaseView InvoiceModel::execute(const GetInvoiceLease& action) {
    if (!action.validate()) {
        throw ValidationError{"GetInvoiceLease: an invoice is required"};
    }
    Lightweight::DataMapper mapper;
    auto const invoice = invoiceView(mapper, *action.invoiceId);
    if (!isVisible(invoice.company)) {
        throw NotFound{"GetInvoiceLease: invoice " + std::to_string(*action.invoiceId) + " does not exist"};
    }
    InvoiceLeaseView view{.invoice = action.invoiceId, .holder = {}, .expiresAt = {}};
    auto const rows =
        mapper.Query<db::InvoiceLeaseRecord>()
            .Where(::Lightweight::FieldNameOf<&db::InvoiceLeaseRecord::invoiceId>, "=", *action.invoiceId)
            .All();
    if (!rows.empty() && rows.front().expiresAt.Value() > nowMillis()) {
        view.holder = std::string{rows.front().holder.Value().ToStringView()};
        view.expiresAt = timestampFromMillis(rows.front().expiresAt.Value());
    }
    return view;
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
ListInvoicesResult InvoiceModel::execute(const ListInvoices& action) {
    if (!action.validate()) {
        throw ValidationError{"ListInvoices: a company is required"};
    }
    ListInvoicesResult result;
    if (!isVisible(action.company)) {
        return result;
    }
    Lightweight::DataMapper mapper;
    auto const rows = mapper.Query<db::InvoiceRecord>()
                          .Where(::Lightweight::FieldNameOf<&db::InvoiceRecord::companyId>, "=", *action.company)
                          .All();
    for (auto const& row : rows) {
        result.invoices.push_back(invoiceView(mapper, static_cast<std::int64_t>(row.id.Value())));
    }
    std::ranges::sort(result.invoices, {}, [](InvoiceView const& invoice) { return *invoice.id; });
    return result;
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
OpenWork<InvoiceView> InvoiceModel::execute(const CountOpenInvoiceWork& action) {
    if (!action.validate()) {
        throw ValidationError{"CountOpenInvoiceWork: a company is required"};
    }
    if (!isVisible(action.company)) {
        return openWork<InvoiceView>(0);
    }
    std::int64_t open = 0;
    Lightweight::DataMapper mapper;
    for (InvoiceState const state : {InvoiceState::Draft, InvoiceState::Submitted}) {
        open += static_cast<std::int64_t>(
            mapper.Query<db::InvoiceRecord>()
                .Where(::Lightweight::FieldNameOf<&db::InvoiceRecord::companyId>, "=", *action.company)
                .Where(::Lightweight::FieldNameOf<&db::InvoiceRecord::state>, "=", static_cast<int>(state))
                .All()
                .size());
    }
    return openWork<InvoiceView>(open);
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
SearchHits<InvoiceView> InvoiceModel::execute(const SearchInvoices& action) {
    if (!action.validate()) {
        throw ValidationError{"SearchInvoices: a company is required"};
    }
    if (action.query.empty() || !isVisible(action.company)) {
        return hitsOf<InvoiceView>({});
    }
    Lightweight::DataMapper mapper;
    std::map<std::int64_t, std::string> clients;
    for (auto const& client :
         mapper.Query<db::BillingClientRecord>()
             .Where(::Lightweight::FieldNameOf<&db::BillingClientRecord::companyId>, "=", *action.company)
             .All()) {
        clients.emplace(client.clientId.Value(), std::string{client.name.Value().ToStringView()});
    }
    auto rows = mapper.Query<db::InvoiceRecord>()
                    .Where(::Lightweight::FieldNameOf<&db::InvoiceRecord::companyId>, "=", *action.company)
                    .All();
    std::ranges::sort(rows, {}, [](db::InvoiceRecord const& row) { return row.id.Value(); });
    std::vector<SearchHit> found;
    for (auto const& row : rows) {
        std::string const number{row.number.Value().ToStringView()};
        auto const client = clients.find(row.clientId.Value());
        std::string const clientName = client == clients.end() ? std::string{} : client->second;
        if (!startsWithFolded(number, action.query) && !startsWithFolded(clientName, action.query)) {
            continue;
        }
        // A draft has no number yet, and is known by its client.
        found.push_back(SearchHit{.title = number.empty() ? clientName : number,
                                  .detail = number.empty() ? std::string{} : clientName,
                                  .screen = std::string{hit_screens::kInvoice},
                                  .params = {{"invoiceId", static_cast<std::int64_t>(row.id.Value())}}});
    }
    return hitsOf<InvoiceView>(std::move(found));
}

}  // namespace lims

// The registrars are compiled here, once, rather than in every translation unit that includes the header.
// The registration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_REGISTER_MODEL_SOURCE(lims::InvoiceModel)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::RecordBillableLine)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::ListBillableLines)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::CreateInvoice)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::SubmitInvoice)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::ApproveInvoice)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::PostInvoice)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::NextApprovalDeadline)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::ListPendingApprovals)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::CountOpenInvoiceWork)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::CountPendingApprovals)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::SearchInvoices)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::GetInvoice)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::GetInvoiceLease)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InvoiceModel, lims::ListInvoices)
// NOLINTEND(misc-const-correctness)
