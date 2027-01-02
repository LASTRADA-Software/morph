// SPDX-License-Identifier: Apache-2.0
//
// Plate layouts: saved whole against the version they were edited from, on the wells the template leaves for samples,
// with samples being worked at the plate's site.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/core/model.hpp>
#include <morph/core/registry.hpp>
#include <string>
#include <utility>
#include <vector>

#include "lims/lab/core/plate_template.hpp"
#include "lims/lab/core/refusal_codes.hpp"
#include "lims/lab/dto/plate_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/plate_model.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/models/org_model.hpp"
#include "lims_test_support.hpp"

using lims::test::FailingStatements;
using lims::test::LabFixture;
using lims::test::ScopedPrincipal;

namespace {

template <typename Action>
auto call(std::string const& principal, Action const& action) {
    ScopedPrincipal const scoped{principal};
    lims::PlateModel model;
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

// A sample at @p site, being worked unless @p started is false.
lims::SampleId sample(std::string const& reference, bool started = true,
                      lims::SiteId site = lims::test::seededSite()) {
    ScopedPrincipal const supervisor{"lab-supervisor"};
    lims::SampleModel model;
    auto const client = model.execute(lims::RegisterClient{.name = "Waterworks"});
    auto const made =
        model.execute(lims::RegisterSample{.siteId = site, .clientId = client.clientId, .reference = reference});
    if (started) {
        model.execute(lims::ReceiveSample{});
        model.execute(lims::StartWork{});
    }
    return made.id;
}

lims::PlateView plate() {
    return call("alice", lims::CreatePlate{.siteId = lims::test::seededSite(), .assay = "ELISA"});
}

lims::SavePlateLayout layout(lims::PlateView const& from, std::vector<lims::PlatePlacement> placements) {
    return {.plateId = from.id, .baseVersion = from.version, .placements = std::move(placements)};
}

lims::SiteId secondSite() {
    ScopedPrincipal const supervisor{"lab-supervisor"};
    lims::OrgModel org;
    return morph::model::executeChecked(org,
                                        lims::CreateSite{.companyId = lims::test::seededCompany(), .name = "Annex"})
        .id;
}

}  // namespace

// Mutations: skip deleting the stored wells (the second save meets the unique index); leave `version` where it was.
TEST_CASE("plates: a save replaces the whole layout and moves the version", "[lims][plate]") {
    LabFixture const fixture;
    auto const first = sample("W-1");
    auto const second = sample("W-2");
    auto const empty = plate();
    CHECK(empty.code == "PL-0001");
    CHECK(empty.version == 1);
    CHECK(empty.wells.empty());

    auto const one =
        call("alice", layout(empty, {{.well = "B3", .sampleId = first}, {.well = "A3", .sampleId = second}}));
    CHECK(one.version == 2);
    CHECK(one.savedBy == "alice");
    REQUIRE(one.wells.size() == 2);
    // In plate order, whatever order they were sent in.
    CHECK(one.wells.at(0).well == "A3");
    CHECK(one.wells.at(0).reference == "W-2");
    CHECK(one.wells.at(1).well == "B3");

    auto const two = call("fiona", layout(one, {{.well = "A3", .sampleId = first}}));
    CHECK(two.version == 3);
    auto const stored = call("tech", lims::GetPlate{.plateId = empty.id});
    CHECK(stored.version == 3);
    CHECK(stored.savedBy == "fiona");
    REQUIRE(stored.wells.size() == 1);
    CHECK(stored.wells.front().sampleId == first);
}

// Mutation: drop `AND version = ` from the claiming update (fiona's save overwrites alice's).
TEST_CASE("plates: a layout edited from an older version is refused, and says who saved", "[lims][plate]") {
    LabFixture const fixture;
    auto const first = sample("W-1");
    auto const second = sample("W-2");
    auto const opened = plate();
    static_cast<void>(call("alice", layout(opened, {{.well = "A3", .sampleId = first}})));
    try {
        static_cast<void>(call("fiona", layout(opened, {{.well = "A4", .sampleId = second}})));
        FAIL("the stale layout was stored");
    } catch (lims::Conflict const& refused) {
        CHECK(refused.code() == lims::kPlateChanged);
        REQUIRE(refused.args().size() == 1);
        CHECK(refused.args().front().value == "alice");
    }
    auto const stored = call("tech", lims::GetPlate{.plateId = opened.id});
    CHECK(stored.version == 2);
    REQUIRE(stored.wells.size() == 1);
    CHECK(stored.wells.front().well == "A3");
}

// Mutation: commit before the wells are written (the version moves and the old layout is gone).
TEST_CASE("plates: a save that fails part way leaves the stored layout", "[lims][plate]") {
    LabFixture const fixture;
    auto const first = sample("W-1");
    auto const second = sample("W-2");
    auto const stored = call("alice", layout(plate(), {{.well = "A3", .sampleId = first}}));
    {
        FailingStatements const failing{"lims_plate_wells", "INSERT", "disk full", "NEW.well = 'A5'"};
        CHECK_THROWS(
            call("alice", layout(stored, {{.well = "A4", .sampleId = first}, {.well = "A5", .sampleId = second}})));
    }
    auto const after = call("tech", lims::GetPlate{.plateId = stored.id});
    CHECK(after.version == stored.version);
    REQUIRE(after.wells.size() == 1);
    CHECK(after.wells.front().well == "A3");
}

// Mutations: skip the state check, or the site check, in requireAvailable; check the kept samples too (the published
// or moved-on sample can no longer stay).
TEST_CASE("plates: a new sample must be worked at the plate's site, a stored one may stay", "[lims][plate]") {
    LabFixture const fixture;
    auto const worked = sample("W-1");
    auto const registeredOnly = sample("W-2", false);
    auto const elsewhere = sample("W-3", true, secondSite());
    auto const opened = plate();
    CHECK(refusal("alice", layout(opened, {{.well = "A3", .sampleId = registeredOnly}})) ==
          lims::kPlateSampleUnavailable);
    CHECK(refusal("alice", layout(opened, {{.well = "A3", .sampleId = elsewhere}})) == lims::kPlateSampleUnavailable);
    CHECK(refusal("alice", layout(opened, {{.well = "A3", .sampleId = lims::SampleId{999}}})) ==
          lims::kPlateSampleUnavailable);
    // A refused save moved nothing.
    auto const stored = call("alice", layout(opened, {{.well = "A3", .sampleId = worked}}));
    {
        ScopedPrincipal const alice{"alice"};
        lims::SampleModel model;
        model.execute(lims::OpenSample{.sampleId = worked});
        model.execute(lims::SubmitForVerification{});
    }
    CHECK(refusal("alice", layout(stored, {{.well = "C7", .sampleId = worked}})).empty());
}

// Mutations: drop the template check, the duplicate well check or the duplicate sample check from `validate`.
TEST_CASE("plates: a layout names each sample well and each sample at most once", "[lims][plate]") {
    lims::SavePlateLayout const good{
        .plateId = lims::PlateId{1},
        .baseVersion = 1,
        .placements = {{.well = "A3", .sampleId = lims::SampleId{1}}, {.well = "H12", .sampleId = lims::SampleId{2}}}};
    CHECK(good.validate());
    auto const with = [&good](std::vector<lims::PlatePlacement> placements) {
        auto changed = good;
        changed.placements = std::move(placements);
        return changed.validate();
    };
    CHECK(with({}));
    CHECK_FALSE(with({{.well = "A1", .sampleId = lims::SampleId{1}}}));
    CHECK_FALSE(with({{.well = "B2", .sampleId = lims::SampleId{1}}}));
    CHECK_FALSE(with({{.well = "I1", .sampleId = lims::SampleId{1}}}));
    CHECK_FALSE(with({{.well = "A3", .sampleId = lims::SampleId{}}}));
    CHECK_FALSE(with({{.well = "A3", .sampleId = lims::SampleId{1}}, {.well = "A3", .sampleId = lims::SampleId{2}}}));
    CHECK_FALSE(with({{.well = "A3", .sampleId = lims::SampleId{1}}, {.well = "A4", .sampleId = lims::SampleId{1}}}));
    CHECK_FALSE(lims::SavePlateLayout{.plateId = lims::PlateId{1}, .baseVersion = 0, .placements = {}}.validate());
}

TEST_CASE("plates: the template leaves 85 wells for samples, and every well reads back from its name",
          "[lims][plate]") {
    std::size_t forSamples = 0;
    for (std::size_t index = 0; index < lims::plate::kWellCount; ++index) {
        auto const position = lims::plate::positionAt(index);
        CHECK(position.index() == index);
        CHECK(lims::plate::parseWell(lims::plate::wellName(position)) == position);
        forSamples += lims::plate::takesSample(lims::plate::wellName(position)) ? 1U : 0U;
    }
    // 96 less eight standards, two controls and the blank.
    CHECK(forSamples == 85);
}

// Mutation: list every plate whatever its site.
TEST_CASE("plates: only people of the site see and save them", "[lims][plate][authorization]") {
    LabFixture const fixture;
    auto const opened = plate();
    static_cast<void>(lims::test::grant("outsider", lims::LimsRole::Analyst, lims::Scope{secondSite()}));
    CHECK(call("outsider", lims::ListPlates{}).plates.empty());
    CHECK(call("nobody", lims::ListPlates{}).plates.empty());
    CHECK(refusal("outsider", lims::GetPlate{.plateId = opened.id}) == "lims.refusal.notFound");
    CHECK(refusal("outsider", layout(opened, {})) == "lims.refusal.forbidden");
    CHECK(refusal("outsider", lims::CreatePlate{.siteId = lims::test::seededSite(), .assay = "ELISA"}) ==
          "lims.refusal.forbidden");
    auto const second = plate();
    auto const listed = call("alice", lims::ListPlates{}).plates;
    REQUIRE(listed.size() == 2);
    CHECK(listed.front().id == second.id);
}
