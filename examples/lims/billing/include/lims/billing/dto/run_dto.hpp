// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/core/records.hpp>
#include <morph/util/datetime.hpp>
#include <optional>
#include <string>
#include <vector>

#include "lims/billing/core/types.hpp"
#include "lims/org/authorization/declared_guard.hpp"
#include "lims/org/core/money.hpp"
#include "lims/org/core/references.hpp"
#include "lims/org/core/types.hpp"

/// @file
/// The billing run: one company's invoices for one calendar month, drafted item by item.

namespace lims {

/// @brief A billing run and how far it has got.
struct BillingRunView {
    /// @brief Its id.
    BillingRunId id;
    /// @brief The company it bills for.
    CompanyId company;
    /// @brief The calendar month it bills, `YYYY-MM`.
    std::string label;
    /// @brief Where it stands.
    BillingRunState state = BillingRunState::Running;
    /// @brief How many (client, site) items it has to draft.
    Count total;
    /// @brief How many of them are drafted.
    Count done;
    /// @brief How many items failed and are skipped for the rest of the run.
    Count failed;
    /// @brief The text of the last failed item's refusal; empty when none failed.
    std::string lastError;
    /// @brief When it started.
    ::morph::time::Timestamp startedAt;
    /// @brief Who started it.
    std::string startedBy;
};

/// @brief Starts a company's billing run for the current month, which a job of the caller's then drafts.
struct StartBillingRun {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The company.
    CompanyId company;

    /// @brief Whether a company is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return company.hasValue(); }

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;
};

/// @brief Drafts the invoice of a run's next pending item: the job a start queues, one step per item.
struct DraftBillingRun {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The run.
    BillingRunId runId;
    /// @brief The item the step before this one settled; empty on the first. The run's items say what is left to
    /// draft,
    ///        so the action reads no more from it than that the job moved.
    std::optional<BillingRunItemId> resume;

    /// @brief Whether a run is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return runId.hasValue(); }

    /// @brief Never sent per keystroke.
    static constexpr bool explicitSubmit = true;
};

/// @brief Starts the run of every company that is due and whose service role the caller holds. The billing schedule's
///        action, sent only as a service principal.
struct StartDueBillingRuns {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief Never sent per keystroke.
    static constexpr bool explicitSubmit = true;
};

/// @brief The runs that were started, as they stand when they start.
struct StartDueBillingRunsResult {
    /// @brief The runs.
    std::vector<BillingRunView> runs;
};

/// @brief Lists a company's billing runs.
struct ListBillingRuns {
    /// @brief The company.
    CompanyId company;

    /// @brief Whether a company is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return company.hasValue(); }
};

/// @brief The runs, by id.
struct ListBillingRunsResult {
    /// @brief The runs.
    std::vector<BillingRunView> runs;
};

}  // namespace lims

BRIDGE_REGISTER_RECORD(lims::BillingRunView, "Billing_Run")
