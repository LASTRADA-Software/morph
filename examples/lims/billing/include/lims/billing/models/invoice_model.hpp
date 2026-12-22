// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <functional>
#include <morph/core/bridge.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/author.hpp>
#include <morph/util/datetime.hpp>
#include <optional>

#include "lims/billing/dto/invoice_dto.hpp"
#include "lims/billing/dto/lease_dto.hpp"
#include "lims/billing/dto/line_dto.hpp"

/// @file
/// `InvoiceModel`: the billable lines published results make, and (as the module grows) the invoices that collect
/// them.

namespace lims {

/// @brief What a company has earned and not yet invoiced, and the invoices that collect it.
///
/// Unkeyed, holding no connection: each `execute()` opens a `Lightweight::DataMapper` for its own duration.
class InvoiceModel {
public:
    /// @brief Turns a published result into a billable line, once per event id.
    ///
    /// Priced at the price in force on the publishing date (`PriceListModel::priceOn`); recorded `Unpriced` with no
    /// amount when there is none, since a consumer that refuses an event stops the relay at that event and every
    /// later event waits behind it. The event id is recorded in the line's own transaction through an
    /// `IReplayLedger`, so a redelivered event answers the line it made.
    /// @param action The event, as billing is told it.
    /// @return The line.
    /// @throws ValidationError if the event names no event id, site, client, sample, result, analysis or date.
    /// @throws Forbidden if the caller is not one of the server's own clients holding the service role at the
    ///         site's company.
    /// @throws NotFound if the site does not exist.
    /// @throws EmptyPrincipalError if no principal is authenticated.
    BillableLineView execute(const RecordBillableLine& action);

    /// @brief Lists the billable lines of the companies the caller can see, filtered by each field the query names.
    /// @param action The filter.
    /// @return The lines by id; none of a company the caller cannot see.
    /// @throws ValidationError if a row holds a state or currency outside its enumeration.
    ListBillableLinesResult execute(const ListBillableLines& action);

    /// @brief Drafts an invoice over every unbilled line of a client at a site, in the client's currency.
    ///
    /// The lines are marked invoiced in the same transaction, so a second draft finds none. Tax is the company's flat
    /// rate on the net total, rounded half-up once.
    /// @param action The company, site and client.
    /// @return The draft, with its lines and totals.
    /// @throws ValidationError if the invoice is not fully named, the site is not the company's, or a line is in
    ///         another currency than the client is billed in.
    /// @throws NotFound if the company or site does not exist, the company has no billing settings, or the client
    ///         is not billed there.
    /// @throws Forbidden if the caller is not a billing clerk at the company.
    /// @throws Conflict if the client has no unbilled line at the site.
    /// @throws OutOfRange if a total does not fit.
    /// @throws EmptyPrincipalError if no principal is authenticated.
    InvoiceView execute(const CreateInvoice& action);

    /// @brief Submits a draft invoice for approval.
    ///
    /// Records who submitted it, its gross in the company's currency, and the approval deadline: now plus the
    /// company's approval hours. An invoice in another currency than its company's is valued at the ledger's rate
    /// valid now, which the handler awaits, and the gross is rounded half-up to the company currency's decimals. The
    /// state moves by a conditional update, so two clerks submitting one invoice at once cannot both succeed; the
    /// update also requires the invoice to be as it was read, so a submission that awaited the rate while the invoice
    /// was edited or submitted elsewhere changes nothing.
    /// @param action The invoice.
    /// @return The submitted invoice.
    /// @throws ValidationError if no invoice is named, or the invoice is in another currency than its company's and
    ///         no rate values it (no ledger is wired, or none is valid now).
    /// @throws NotFound if there is no such invoice.
    /// @throws Forbidden if the caller is not a billing clerk at the invoice's company.
    /// @throws IllegalTransition if the invoice is not a draft.
    /// @throws Conflict if the invoice was submitted or its totals changed meanwhile, or another editor holds a live
    ///         lease on it (the submitter's own lease is no obstacle).
    /// @throws OutOfRange if the converted gross does not fit.
    /// @throws EmptyPrincipalError if no principal is authenticated.
    ::core::async::Task<InvoiceView> execute(SubmitInvoice action);

    /// @brief Approves a submitted invoice.
    ///
    /// The approver holds the invoice approver role at the invoice's site before its deadline and at its company
    /// from the deadline on, has a value limit there that covers the invoice's gross, and neither created nor
    /// submitted it. The state moves by a conditional update, so two approvers acting at once cannot both succeed.
    /// @param action The invoice.
    /// @return The approved invoice.
    /// @throws ValidationError if no invoice is named, or the submission recorded no company-currency gross.
    /// @throws NotFound if there is no such invoice.
    /// @throws IllegalTransition if the invoice is not submitted.
    /// @throws Forbidden if the caller may not approve it.
    /// @throws Conflict if the invoice was approved meanwhile.
    /// @throws EmptyPrincipalError if no principal is authenticated.
    InvoiceView execute(const ApproveInvoice& action);

    /// @brief Posts an approved invoice to the ledger and numbers it.
    ///
    /// Builds the invoice's posting (`postingFor`), valued at the ledger's rate on the posting date for an invoice in
    /// another currency, and has the ledger record it through the installed `LedgerPort`: as the ledger's own action,
    /// which commits alone before billing's transaction, or through billing's open mapper, in billing's transaction.
    /// Billing then assigns the next number of the entry's fiscal year, marks the invoice posted with its entry, and
    /// commits. The number is assigned in billing's commit, so no failure leaves a hole in the series.
    ///
    /// A dispatched posting asks the ledger first for an entry under the invoice's key. One that exists is the first
    /// commit of an attempt that failed before the second; the invoice is numbered against it, in the fiscal year of
    /// its date, and nothing is built or recorded again. So a retry converges on that entry whatever the billing
    /// settings, the rates or the day have become since, and fails only for what stops the second commit itself (a
    /// busy database, an invoice posted meanwhile). The shared transaction leaves no entry behind a failure.
    /// @param action The invoice.
    /// @return The posted invoice.
    /// @throws ValidationError if no invoice is named, no ledger is wired, or no rate is valid on the posting date.
    /// @throws NotFound if there is no such invoice.
    /// @throws Forbidden if the caller is not a billing clerk at the invoice's company.
    /// @throws IllegalTransition if the invoice is not approved.
    /// @throws Conflict if the invoice was posted meanwhile, the database was busy, or the ledger refuses the entry
    ///         (a closed period).
    /// @throws EmptyPrincipalError if no principal is authenticated.
    ::core::async::Task<InvoiceView> execute(PostInvoice action);

    /// @brief The next instant, after now, at which a submitted invoice's approval moves from its site to its
    ///        company: the earliest deadline still ahead. The invoices an approver may approve change at that
    ///        instant with no action behind it.
    /// @param action Carries nothing.
    /// @return The instant, or nothing when no submitted invoice has a deadline ahead.
    std::optional<::morph::time::DateTime> execute(const NextApprovalDeadline& action);

    /// @brief Lists the submitted invoices the caller could approve now, judged by the rule `ApproveInvoice` is.
    /// @param action The query.
    /// @return The invoices by id.
    ListInvoicesResult execute(const ListPendingApprovals& action);

    /// @brief Counts the invoices at a company that are drafts or submitted, among those the caller can see.
    /// @param action The company.
    /// @return The count; nothing is counted at a company the caller cannot see.
    /// @throws ValidationError if no company is named.
    OpenWork<InvoiceView> execute(const CountOpenInvoiceWork& action);

    /// @brief Counts the submitted invoices at a company that the caller could approve now.
    /// @param action The company.
    /// @return The count, by the rule `ListPendingApprovals` lists by.
    /// @throws ValidationError if no company is named.
    OpenWork<InvoiceView> execute(const CountPendingApprovals& action);

    /// @brief Finds invoices at a company whose number or client's name starts with the text, ignoring case, among
    ///        those the caller can see.
    /// @param action The text and the company.
    /// @return At most eight hits, in id order, and how many invoices matched.
    /// @throws ValidationError if no company is named.
    SearchHits<InvoiceView> execute(const SearchInvoices& action);

    /// @brief Reads one invoice.
    /// @param action The invoice.
    /// @return It, with its lines.
    /// @throws ValidationError if no invoice is named.
    /// @throws NotFound if there is no such invoice, or it is of a company the caller cannot see.
    InvoiceView execute(const GetInvoice& action);

    /// @brief Reads who holds an invoice's edit lease.
    /// @param action The invoice.
    /// @return The lease; its holder is empty when the invoice is free or its lease has lapsed.
    /// @throws ValidationError if no invoice is named.
    /// @throws NotFound if there is no such invoice, or it is of a company the caller cannot see.
    InvoiceLeaseView execute(const GetInvoiceLease& action);

    /// @brief Lists a company's invoices.
    /// @param action The company.
    /// @return Its invoices by id; none when the caller cannot see the company.
    /// @throws ValidationError if no company is named.
    ListInvoicesResult execute(const ListInvoices& action);

    /// @brief Stores the line of an event, answering the line an earlier or concurrent delivery made.
    ///
    /// The seam under `RecordBillableLine` after its checks, run through `morph::offline::applyOnce`. Two deliveries
    /// of one event race on the unique index of consumed events: the loser's record reports `AlreadyRecorded`, its
    /// line rolls back, and it answers the winner's line. This is not an action: it checks nothing, so a caller must
    /// already have authorized the event.
    /// @param action The event, already validated and authorized.
    /// @param company The company that bills it.
    /// @param betweenLookupAndWrite Called once the lookup found no earlier delivery and before the write; a test
    ///        delivers the winner here. Empty in production.
    /// @return The line.
    /// @throws Lightweight::SqlException if the write fails.
    /// @throws morph::offline::GuardedWriteError if the record reports the event recorded and no line is found for it.
    [[nodiscard]] static BillableLineView storeLine(RecordBillableLine const& action, CompanyId company,
                                                    std::function<void()> const& betweenLookupAndWrite);
};

}  // namespace lims

// Each action's declared rule must be visible wherever the action is executed: the guard the action names judges it.
#include "lims/billing/authorization/billing_authorization.hpp"

// The declaration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_DECLARE_MODEL(lims::InvoiceModel, "InvoiceModel")
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::RecordBillableLine, "RecordBillableLine")
BRIDGE_REGISTER_EFFECTS(lims::RecordBillableLine, ::morph::effects::changes<lims::BillableLineView>)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::ListBillableLines, "ListBillableLines", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::CreateInvoice, "CreateInvoice")
BRIDGE_REGISTER_EFFECTS(lims::CreateInvoice, ::morph::effects::changes<lims::InvoiceView>,
                        ::morph::effects::changes<lims::BillableLineView>)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::SubmitInvoice, "SubmitInvoice")
BRIDGE_REGISTER_EFFECTS(lims::SubmitInvoice, ::morph::effects::changes<lims::InvoiceView>)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::ApproveInvoice, "ApproveInvoice")
BRIDGE_REGISTER_EFFECTS(lims::ApproveInvoice, ::morph::effects::updates<lims::InvoiceView>)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::PostInvoice, "PostInvoice")
BRIDGE_REGISTER_EFFECTS(lims::PostInvoice, ::morph::effects::updates<lims::InvoiceView>)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::ListPendingApprovals, "ListPendingApprovals",
                      ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::NextApprovalDeadline, "NextApprovalDeadline",
                      ::morph::model::Loggable::No)
BRIDGE_REGISTER_CHANGES_AT(lims::InvoiceModel, lims::NextApprovalDeadline, lims::InvoiceView)
// The shell's open-work counts and search over the invoices.
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::CountOpenInvoiceWork, "CountOpenInvoiceWork",
                      ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::CountPendingApprovals, "CountPendingApprovals",
                      ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::SearchInvoices, "SearchInvoices", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::GetInvoice, "GetInvoice", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::GetInvoiceLease, "GetInvoiceLease", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InvoiceModel, lims::ListInvoices, "ListInvoices", ::morph::model::Loggable::No)
// NOLINTEND(misc-const-correctness)

/// @brief Invoices keep no state between actions.
///        A shell part reads it through one shared instance, which a screen document may name only for a model that
///        keeps no state; the fact is declared here so that no translation unit sees the model without it.
template <>
struct morph::ui::author::ModelFacts<lims::InvoiceModel> {
    /// @brief A shared instance is equivalent to a private one.
    static constexpr bool stateless = true;
};
