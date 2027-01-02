// SPDX-License-Identifier: Apache-2.0
//
// One registration for each thing BRIDGE_REGISTER_JOB must refuse. The file must not compile, and the compiler must
// give each refusal's message; see tests/CMakeLists.txt and test_jobs.cpp.

#include <chrono>
#include <morph/jobs/job.hpp>
#include <optional>
#include <string>

struct Cursor {
    int after = 0;
};
struct Summary {
    std::string id;
};
struct StepWithoutResume {
    int value = 0;
};
struct ResumeWithoutStep {
    std::optional<Cursor> resume;
};
struct Plain {
    int value = 0;
};
struct PlainToo {
    int value = 0;
};
struct PlainAsWell {
    int value = 0;
};
struct WithSecret {
    morph::Secret<std::string> password;
};
struct Create {
    std::string name;
};
struct Stateless {
    static morph::jobs::Step<Summary, Cursor> execute(StepWithoutResume const& /*action*/) { return {}; }
    static Summary execute(ResumeWithoutStep const& /*action*/) { return {}; }
    static Summary execute(Plain const& /*action*/) { return {}; }
    static Summary execute(PlainToo const& /*action*/) { return {}; }
    static Summary execute(PlainAsWell const& /*action*/) { return {}; }
    static Summary execute(WithSecret const& /*action*/) { return {}; }
};
// Its key is known only once the action has run, so a step could not say which instance it runs on.
struct KeyedByResult {
    using PrimaryKey = std::string;
    static Summary execute(Create const& /*action*/) { return {}; }
};
BRIDGE_KEY_FROM_RESULT(Create, &Summary::id);

template <>
struct morph::model::ModelFacts<Stateless> {
    static constexpr bool stateless = true;
};

BRIDGE_REGISTER_MODEL(Stateless, "Stateless")
BRIDGE_REGISTER_MODEL(KeyedByResult, "KeyedByResult")
BRIDGE_REGISTER_ACTION(Stateless, StepWithoutResume, "StepWithoutResume")
BRIDGE_REGISTER_ACTION(Stateless, ResumeWithoutStep, "ResumeWithoutStep")
BRIDGE_REGISTER_ACTION(Stateless, Plain, "Plain")
BRIDGE_REGISTER_ACTION(Stateless, PlainToo, "PlainToo")
BRIDGE_REGISTER_ACTION(Stateless, PlainAsWell, "PlainAsWell")
BRIDGE_REGISTER_ACTION(Stateless, WithSecret, "WithSecret")
BRIDGE_REGISTER_ACTION(KeyedByResult, Create, "Create")

BRIDGE_REGISTER_JOB(Stateless, StepWithoutResume)
BRIDGE_REGISTER_JOB(Stateless, ResumeWithoutStep)
BRIDGE_REGISTER_JOB(KeyedByResult, Create)
BRIDGE_REGISTER_JOB(Stateless, Plain, (morph::jobs::JobOptions{.repeat = morph::jobs::Repeat{.attempts = 1}}))
BRIDGE_REGISTER_JOB(Stateless, PlainToo, (morph::jobs::JobOptions{.keepFor = std::chrono::seconds{59}}))
BRIDGE_REGISTER_JOB(Stateless, PlainAsWell, (morph::jobs::JobOptions{.lane = static_cast<morph::jobs::Lane>(3)}))
BRIDGE_REGISTER_JOB(Stateless, WithSecret)
