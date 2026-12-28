// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <morph/core/bridge.hpp>
#include <morph/jobs/job.hpp>

struct DupJobAction {
    int value = 0;
};
struct DupJobModel {
    int execute(DupJobAction const& action) { return action.value; }
};
template <>
struct morph::model::ModelFacts<DupJobModel> {
    static constexpr bool stateless = true;
};

BRIDGE_REGISTER_MODEL(DupJobModel, "Dup_JobModel")
BRIDGE_REGISTER_ACTION(DupJobModel, DupJobAction, "Dup_JobAction")
