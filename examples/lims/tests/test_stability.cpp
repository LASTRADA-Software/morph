// SPDX-License-Identifier: Apache-2.0
//
// Stability studies: created whole or not at all, with pulls on calendar months, each taken once.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/core/model.hpp>
#include <morph/core/registry.hpp>
#include <morph/util/datetime.hpp>
#include <string>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "lims/lab/core/refusal_codes.hpp"
#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/stability_dto.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/stability_model.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/models/org_model.hpp"
#include "lims_test_support.hpp"

using lims::test::at;
using lims::test::FailingStatements;
using lims::test::LabFixture;
using lims::test::ScopedPrincipal;
using morph::ladder::ScopedClockOverride;
using morph::time::Timestamp;

namespace {

template <typename Action>
auto call(std::string const& principal, Action const& action) {
    ScopedPrincipal const scoped{principal};
    lims::StabilityModel model;
    return morph::model::executeChecked(model, action);
}

template <typename Action>
std::string refusal(std::string const& principal, Action const& action) {
    try {
        static_cast<void>(call(principal, action));
        return {};
    } catch (lims::LimsError const& error) {
        return error.code();
    }
}

lims::AnalysisId analysis(std::string const& name) {
    ScopedPrincipal const tech{"tech"};
    lims::AnalysisCatalogModel catalog;
    return catalog.execute(lims::DefineAnalysis{.name = name, .canonicalUnit = "mg_per_L", .decimalPlaces = 3})
        .analysisId;
}

lims::Count containers(std::int64_t count) {
    return lims::Count{morph::math::Rational{count, morph::math::DecimalPlaces{0}}};
}

// Three pulls at 25 °C and two at 40 °C, two containers each, ten set aside.
lims::CreateStabilityStudy study(lims::AnalysisId assay) {
    return {.siteId = lims::test::seededSite(),
            .product = "Paracetamol 500 mg",
            .lot = "L-26-0381",
            .startsOn = Timestamp{at(2027, 1, 31, 0)},
            .containersSetAside = containers(10),
            .containersPerPull = containers(2),
            .conditions = {{.condition = lims::StorageCondition::LongTerm, .months = {0, 3, 12}},
                           {.condition = lims::StorageCondition::Accelerated, .months = {1, 3}}},
            .tests = {{.analysisId = assay, .timing = lims::StabilityTestTiming::EveryPull}}};
}

}  // namespace

// Mutations: let 31 January plus one month run into March; compute a month as 30 days.
TEST_CASE("stability: a study is created with every pull on its calendar month", "[lims][stability]") {
    LabFixture const fixture;
    auto const created = call("alice", study(analysis("Assay")));
    CHECK(created.code == "STB-0001");
    CHECK(created.createdBy == "alice");
    CHECK(created.pulls == 5);
    CHECK(created.pullsTaken == 0);
    CHECK(created.nextPullAt == Timestamp{at(2027, 1, 31, 0)});
    REQUIRE(created.tests.size() == 1);

    auto const pulls = call("tech", lims::ListStabilityPulls{.studyId = created.id}).pulls;
    REQUIRE(pulls.size() == 5);
    CHECK(pulls.at(0).month == 0);
    // The last day of February, not a day in March.
    CHECK(pulls.at(1).dueAt == Timestamp{at(2027, 2, 28, 0)});
    CHECK(pulls.at(1).condition == lims::StorageCondition::Accelerated);
    // Two pulls of one day, by condition.
    CHECK(pulls.at(2).dueAt == Timestamp{at(2027, 4, 30, 0)});
    CHECK(pulls.at(2).condition == lims::StorageCondition::LongTerm);
    CHECK(pulls.at(3).dueAt == Timestamp{at(2027, 4, 30, 0)});
    CHECK(pulls.at(3).condition == lims::StorageCondition::Accelerated);
    CHECK(pulls.at(4).dueAt == Timestamp{at(2028, 1, 31, 0)});
    CHECK_FALSE(pulls.at(4).takenAt.hasValue());
}

// Mutations: compare with `>=` (the study that uses every container is refused); drop the check.
TEST_CASE("stability: the pulls may use every container set aside and no more", "[lims][stability]") {
    LabFixture const fixture;
    auto const assay = analysis("Assay");
    CHECK(refusal("alice", study(assay)).empty());
    auto tooFew = study(assay);
    tooFew.containersSetAside = containers(9);
    try {
        static_cast<void>(call("alice", tooFew));
        FAIL("the study was created without its containers");
    } catch (lims::ValidationError const& refused) {
        CHECK(refused.code() == lims::kStabilityContainers);
        REQUIRE(refused.args().size() == 2);
        CHECK(refused.args().at(0).value == "10");
        CHECK(refused.args().at(1).value == "9");
    }
    CHECK(call("tech", lims::ListStabilityStudies{}).studies.size() == 1);
}

// Mutation: commit after the study's row (the study stays with no pulls).
TEST_CASE("stability: a study whose tests cannot be stored is not stored at all", "[lims][stability]") {
    LabFixture const fixture;
    auto const assay = analysis("Assay");
    {
        FailingStatements const failing{"lims_stability_tests", "INSERT", "disk full"};
        CHECK_THROWS(call("alice", study(assay)));
    }
    CHECK(call("tech", lims::ListStabilityStudies{}).studies.empty());
    CHECK(refusal("alice", study(lims::AnalysisId{999})) == "lims.refusal.notFound");
}

// Mutation: drop `AND taken_at = 0` from the claiming update (the second person takes the pull over).
TEST_CASE("stability: a pull is taken once, and moves its study on", "[lims][stability]") {
    LabFixture const fixture;
    auto const created = call("alice", study(analysis("Assay")));
    auto const pulls = call("tech", lims::ListStabilityPulls{.studyId = created.id}).pulls;
    REQUIRE(pulls.size() == 5);
    ScopedClockOverride const clock{at(2027, 1, 31, 10)};
    auto const taken = call("alice", lims::RecordStabilityPull{.pullId = pulls.at(0).id});
    CHECK(taken.takenBy == "alice");
    CHECK(taken.takenAt == Timestamp{at(2027, 1, 31, 10)});
    CHECK(refusal("fiona", lims::RecordStabilityPull{.pullId = pulls.at(0).id}) == "lims.refusal.illegalTransition");
    auto const after = call("tech", lims::ListStabilityStudies{}).studies.front();
    CHECK(after.pullsTaken == 1);
    CHECK(after.nextPullAt == Timestamp{at(2027, 2, 28, 0)});
    CHECK(call("tech", lims::ListStabilityPulls{.studyId = created.id}).pulls.front().takenBy == "alice");
}

TEST_CASE("stability: only people of the site see and change its studies", "[lims][stability][authorization]") {
    LabFixture const fixture;
    auto const assay = analysis("Assay");
    auto const created = call("alice", study(assay));
    auto const pull = call("alice", lims::ListStabilityPulls{.studyId = created.id}).pulls.front().id;
    lims::SiteId annex;
    {
        ScopedPrincipal const supervisor{"lab-supervisor"};
        lims::OrgModel org;
        annex = morph::model::executeChecked(
                    org, lims::CreateSite{.companyId = lims::test::seededCompany(), .name = "Annex"})
                    .id;
    }
    static_cast<void>(lims::test::grant("outsider", lims::LimsRole::Analyst, lims::Scope{annex}));
    CHECK(call("outsider", lims::ListStabilityStudies{}).studies.empty());
    CHECK(refusal("outsider", lims::ListStabilityPulls{.studyId = created.id}) == "lims.refusal.notFound");
    CHECK(refusal("outsider", lims::RecordStabilityPull{.pullId = pull}) == "lims.refusal.forbidden");
    CHECK(refusal("outsider", study(assay)) == "lims.refusal.forbidden");
}

// Mutations: accept a month outside `kStabilityMonths`, a repeated month, a repeated condition, a condition without
// months, or a repeated test.
TEST_CASE("stability: a malformed study is refused before anything is read", "[lims][stability]") {
    auto const spoiled = [](auto const& spoil) {
        auto action = study(lims::AnalysisId{1});
        spoil(action);
        return !action.validate();
    };
    CHECK(study(lims::AnalysisId{1}).validate());
    CHECK(spoiled([](auto& action) { action.product.clear(); }));
    CHECK(spoiled([](auto& action) { action.lot.assign(65, 'x'); }));
    CHECK(spoiled([](auto& action) { action.startsOn = {}; }));
    CHECK(spoiled([](auto& action) { action.containersPerPull = containers(0); }));
    CHECK(spoiled([](auto& action) { action.containersSetAside = lims::Count{}; }));
    CHECK(spoiled([](auto& action) {
        action.containersPerPull = lims::Count{morph::math::Rational{
            morph::math::Numerator{3}, morph::math::Denominator{2}, morph::math::DecimalPlaces{1}}};
    }));
    CHECK(spoiled([](auto& action) { action.containersSetAside = containers(lims::kMaxStabilityContainers + 1); }));
    CHECK(spoiled([](auto& action) { action.conditions.clear(); }));
    CHECK(spoiled([](auto& action) { action.conditions.front().months.clear(); }));
    CHECK(spoiled([](auto& action) { action.conditions.front().months = {2}; }));
    CHECK(spoiled([](auto& action) { action.conditions.front().months = {3, 3}; }));
    CHECK(spoiled([](auto& action) { action.conditions.push_back(action.conditions.front()); }));
    CHECK(spoiled([](auto& action) { action.tests.clear(); }));
    CHECK(spoiled([](auto& action) { action.tests.push_back(action.tests.front()); }));
}
