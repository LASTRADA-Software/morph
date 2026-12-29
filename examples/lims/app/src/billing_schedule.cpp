// SPDX-License-Identifier: Apache-2.0
#include "lims/app/billing_schedule.hpp"

#include <memory>
#include <morph/jobs/schedule.hpp>
#include <string>

#include "lims/app/service_principals.hpp"
#include "lims/billing/models/billing_run_model.hpp"
#include "lims/org/db/job_store.hpp"

namespace lims::app {

::morph::jobs::JobsConfig jobsConfig() {
    ::morph::jobs::JobsConfig config;
    config.store = std::make_shared<SqlJobStore>();
    config.schedules.push_back(::morph::jobs::schedule<BillingRunModel>(
        "lims.billing", ::morph::jobs::Daily{.at = {.hour = 0, .minute = 5}, .zone = "UTC"},
        std::string{kSchedulePrincipal}, StartDueBillingRuns{}));
    return config;
}

}  // namespace lims::app
