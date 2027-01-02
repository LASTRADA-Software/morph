// SPDX-License-Identifier: Apache-2.0
//
// The console's reads: the unfinished samples by state, and an analysis's latest readings against its specification.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/core/effects.hpp>
#include <morph/core/model.hpp>
#include <morph/core/registry.hpp>
#include <morph/util/rational.hpp>
#include <string>

#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/overview_dto.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/lab_overview_model.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/models/org_model.hpp"
#include "lims_test_support.hpp"

using lims::test::LabFixture;
using lims::test::ScopedPrincipal;

namespace {

template <typename Action>
auto call(std::string const& principal, Action const& action) {
    ScopedPrincipal const scoped{principal};
    lims::LabOverviewModel model;
    return morph::model::executeChecked(model, action);
}

lims::Concentration milligrams(std::int64_t value) {
    return lims::Concentration{morph::math::Rational{morph::math::Numerator{value}, morph::math::Denominator{1},
                                                     morph::math::DecimalPlaces{3}}};
}

// Nitrate, specified from 10 to 20 mg/L.
lims::DefineAnalysisResult nitrate() {
    ScopedPrincipal const tech{"tech"};
    lims::AnalysisCatalogModel catalog;
    return catalog.execute(lims::DefineAnalysis{.name = "Nitrate",
                                                .canonicalUnit = "mg_per_L",
                                                .decimalPlaces = 3,
                                                .specLow = lims::AnalysisBound{.numerator = 10, .denominator = 1},
                                                .specHigh = lims::AnalysisBound{.numerator = 20, .denominator = 1},
                                                .limitOfDetection = {},
                                                .upperDetectionLimit = {}});
}

// A sample being worked, with one reading of @p value under @p version; its model, attached, in @p model.
void captured(lims::SampleModel& model, lims::AnalysisVersionId version, std::string const& reference,
              std::int64_t value) {
    auto const client = model.execute(lims::RegisterClient{.name = "Waterworks"});
    model.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = reference});
    model.execute(lims::ReceiveSample{});
    model.execute(lims::StartWork{});
    model.execute(lims::CaptureConcentration{.analysisVersionId = version, .value = milligrams(value)});
}

}  // namespace

// Mutations: count rejected or published samples; count a published sample's finding; drop the visible-site filter.
TEST_CASE("lab overview: unfinished samples are counted by state at the caller's sites", "[lims][overview]") {
    LabFixture const fixture;
    auto const version = nitrate().versionId;
    {
        ScopedPrincipal const tech{"tech"};
        lims::SampleModel registered;
        auto const client = registered.execute(lims::RegisterClient{.name = "Waterworks"});
        registered.execute(
            lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "W-1"});
        lims::SampleModel rejected;
        rejected.execute(
            lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "W-2"});
        rejected.execute(lims::RejectSample{.reason = "Broken"});
        lims::SampleModel working;
        captured(working, version, "W-3", 25);
        lims::SampleModel waiting;
        captured(waiting, version, "W-4", 15);
        waiting.execute(lims::SubmitForVerification{});
    }
    auto const seen = call("alice", lims::GetLabOverview{});
    CHECK(seen.registered == 1);
    CHECK(seen.received == 0);
    CHECK(seen.inProgress == 1);
    CHECK(seen.toBeVerified == 1);
    CHECK(seen.outOfSpec == 1);

    auto const unseen = call("nobody", lims::GetLabOverview{});
    CHECK(unseen.registered + unseen.inProgress + unseen.toBeVerified + unseen.outOfSpec == 0);
}

// Mutations: answer the oldest readings rather than the latest; take the limits from the version the readings were
// captured under rather than the current one; drop the visible-site filter.
TEST_CASE("lab overview: a control chart holds the latest readings against the current limits", "[lims][overview]") {
    LabFixture const fixture;
    auto const analysis = nitrate();
    {
        ScopedPrincipal const tech{"tech"};
        for (std::size_t index = 0; index < lims::kControlChartPoints + 2; ++index) {
            lims::SampleModel model;
            captured(model, analysis.versionId, "W-" + std::to_string(index), static_cast<std::int64_t>(index));
        }
        lims::AnalysisCatalogModel catalog;
        catalog.execute(lims::ReviseAnalysis{.analysisId = analysis.analysisId,
                                             .canonicalUnit = "mg_per_L",
                                             .decimalPlaces = 3,
                                             .specLow = {},
                                             .specHigh = lims::AnalysisBound{.numerator = 30, .denominator = 1},
                                             .limitOfDetection = {},
                                             .upperDetectionLimit = {}});
    }
    auto const chart = call("alice", lims::GetControlChart{.analysisId = analysis.analysisId});
    CHECK(chart.name == "Nitrate");
    CHECK_FALSE(chart.specLow.hasValue());
    CHECK(chart.specHigh == milligrams(30));
    REQUIRE(chart.points.size() == lims::kControlChartPoints);
    CHECK(chart.points.front().reference == "W-2");
    CHECK(chart.points.front().value == milligrams(2));
    // As it was judged when it was captured, under 10 to 20.
    CHECK(chart.points.front().outOfSpec);
    CHECK_FALSE(chart.points.at(10).outOfSpec);
    CHECK(chart.points.back().reference == "W-21");

    CHECK(call("nobody", lims::GetControlChart{.analysisId = analysis.analysisId}).points.empty());
    CHECK_THROWS_AS(call("alice", lims::GetControlChart{.analysisId = lims::AnalysisId{999}}), lims::NotFound);
}
