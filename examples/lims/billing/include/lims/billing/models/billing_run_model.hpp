// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <morph/core/bridge.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/model_facts.hpp>
#include <morph/core/registry.hpp>
#include <morph/jobs/job.hpp>

#include "lims/billing/dto/invoice_dto.hpp"
#include "lims/billing/dto/line_dto.hpp"
#include "lims/billing/dto/run_dto.hpp"

/// @file
/// `BillingRunModel`: the monthly billing run. Its items are billing's record of what was billed, and a job drafts
/// them, so a run interrupted anywhere goes on where it stood.

namespace lims {

/// @brief A company's invoices for one calendar month, drafted item by item.
///
/// A run belongs to a company and a month, at most one per pair. Starting it writes one item per client and site with
/// unbilled lines, and queues the job that drafts them, in one transaction. Each step of the job drafts one item's
/// invoice and marks the item done in one transaction, so an interruption leaves each item either wholly done or
/// wholly pending, and a repeated step drafts only what is pending. Holds nothing: each `execute()` opens a
/// `Lightweight::DataMapper` for its own duration.
class BillingRunModel {
public:
    /// @brief Starts the company's run for the month of now, and queues the job of the caller's that drafts it.
    /// @param action The company.
    /// @return The run, with every item pending.
    /// @throws ValidationError if no company is named.
    /// @throws NotFound if the company has no billing settings.
    /// @throws Forbidden if the caller is not a billing clerk at the company.
    /// @throws Conflict if the company already ran this month.
    /// @throws EmptyPrincipalError if no principal is authenticated.
    BillingRunView execute(const StartBillingRun& action);

    /// @brief Drafts the invoice of the run's first pending item, or finishes the run when none is left.
    ///
    /// An item with no unbilled line left is done, with no invoice. An item the domain refuses is marked failed with
    /// the refusal, and the run goes on.
    /// @param action The run.
    /// @return The item as the next step's cursor, or the finished run; and how many of the run's items are settled.
    /// @throws ValidationError if the run is not named.
    /// @throws NotFound if the run does not exist.
    /// @throws Forbidden if the caller is neither a billing clerk nor a service principal at the run's company.
    /// @throws std::runtime_error if another draft took the item or its lines meanwhile; it is as it was, and a later
    ///         attempt judges it again.
    /// @throws EmptyPrincipalError if no principal is authenticated.
    ::morph::jobs::Step<BillingRunView, BillingRunItemId> execute(const DraftBillingRun& action);

    /// @brief Starts the run of every company due and served, and queues the job of each.
    ///
    /// A company is due once the day of the month has reached its billing day and it has no run for the month. The
    /// caller serves a company where it holds the service role, so the role assignments say what the schedule may do.
    /// A run the caller started earlier and whose job is gone unfinished gets a new job.
    /// @param action Nothing: the clock says what is due.
    /// @return The runs it started.
    /// @throws Forbidden if the caller is not one of the server's own principals holding the service role.
    /// @throws EmptyPrincipalError if no principal is authenticated.
    StartDueBillingRunsResult execute(const StartDueBillingRuns& action);

    /// @brief Lists the runs of a company the caller can see.
    /// @param action The company.
    /// @return Its runs by id; none when the caller cannot see the company.
    /// @throws ValidationError if no company is named, or a row holds a state outside its enumeration.
    ListBillingRunsResult execute(const ListBillingRuns& action);
};

}  // namespace lims

/// @brief A step of a job runs on an instance of its own.
template <>
struct morph::model::ModelFacts<lims::BillingRunModel> {
    static constexpr bool stateless = true;
};

// Each action's declared rule must be visible wherever the action is executed: the guard the action names judges it.
#include "lims/billing/authorization/billing_authorization.hpp"

// The declaration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_DECLARE_MODEL(lims::BillingRunModel, "BillingRunModel")
BRIDGE_DECLARE_ACTION(lims::BillingRunModel, lims::StartBillingRun, "StartBillingRun")
BRIDGE_REGISTER_EFFECTS(lims::StartBillingRun, ::morph::effects::changes<lims::BillingRunView>,
                        ::morph::effects::changes<lims::InvoiceView>,
                        ::morph::effects::changes<lims::BillableLineView>)
BRIDGE_DECLARE_ACTION(lims::BillingRunModel, lims::DraftBillingRun, "DraftBillingRun")
BRIDGE_REGISTER_EFFECTS(lims::DraftBillingRun, ::morph::effects::changes<lims::BillingRunView>,
                        ::morph::effects::changes<lims::InvoiceView>,
                        ::morph::effects::changes<lims::BillableLineView>)
BRIDGE_DECLARE_ACTION(lims::BillingRunModel, lims::StartDueBillingRuns, "StartDueBillingRuns")
BRIDGE_REGISTER_EFFECTS(lims::StartDueBillingRuns, ::morph::effects::changes<lims::BillingRunView>,
                        ::morph::effects::changes<lims::InvoiceView>,
                        ::morph::effects::changes<lims::BillableLineView>)
BRIDGE_DECLARE_ACTION(lims::BillingRunModel, lims::ListBillingRuns, "ListBillingRuns", ::morph::model::Loggable::No)
// The unique company and month, and the claim of an item and of its lines, are what makes repeating either safe. A
// failed job of a run is gone within the day, so that the next day's start finds the run without one.
BRIDGE_REGISTER_JOB(lims::BillingRunModel, lims::DraftBillingRun,
                    .repeat = ::morph::jobs::Repeat{.attempts = 20,
                                                    .first = std::chrono::seconds{1},
                                                    .most = std::chrono::minutes{10}},
                    .keepFor = std::chrono::hours{12})
BRIDGE_REGISTER_JOB(lims::BillingRunModel, lims::StartDueBillingRuns, .repeat = ::morph::jobs::Repeat{})
// NOLINTEND(misc-const-correctness)
