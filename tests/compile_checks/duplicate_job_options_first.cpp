// SPDX-License-Identifier: Apache-2.0
//
// Half of a process that registers one action as a job with other options in each translation unit. Its static
// initialisation must stop with the message about the options before main runs.

#include "duplicate_job_options.hpp"

BRIDGE_REGISTER_JOB(DupJobModel, DupJobAction, morph::jobs::JobOptions{})

#include <cstdio>

int main() {
    std::puts("REACHED MAIN");
    return 0;
}
