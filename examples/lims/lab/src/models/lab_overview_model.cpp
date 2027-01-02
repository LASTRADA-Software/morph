// SPDX-License-Identifier: Apache-2.0
#include "lims/lab/models/lab_overview_model.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <morph/util/rational.hpp>
#include <optional>
#include <ranges>
#include <string>
#include <tuple>
#include <vector>

#include "lims/lab/db/lims_entity.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/core/model_support.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims {

namespace {

// The samples at the sites the caller can see, by id.
[[nodiscard]] std::map<std::int64_t, db::SampleRecord> visibleSamples(Lightweight::DataMapper& mapper) {
    std::vector<std::int64_t> sites;
    for (SiteId const site : OrgModel::visibleSites(currentPrincipal())) {
        sites.push_back(*site);
    }
    std::map<std::int64_t, db::SampleRecord> samples;
    if (sites.empty()) {
        return samples;
    }
    for (auto const& row : mapper.Query<db::SampleRecord>()
                               .WhereIn(::Lightweight::FieldNameOf<&db::SampleRecord::siteId>, sites)
                               .All()) {
        samples.emplace(static_cast<std::int64_t>(row.id.Value()), row);
    }
    return samples;
}

[[nodiscard]] Concentration concentrationOf(std::optional<std::int64_t> const& numerator,
                                            std::optional<std::int64_t> const& denominator, int places) {
    if (!numerator.has_value() || !denominator.has_value() || *denominator == 0) {
        return {};
    }
    return Concentration{::morph::math::Rational{::morph::math::Numerator{*numerator},
                                                 ::morph::math::Denominator{*denominator},
                                                 ::morph::math::DecimalPlaces{static_cast<std::uint32_t>(places)}}};
}

}  // namespace

// Action handlers: the registry calls each on the instance, like every other.
// NOLINTBEGIN(readability-convert-member-functions-to-static)

LabOverviewView LabOverviewModel::execute(const GetLabOverview& action) {
    static_cast<void>(action);
    Lightweight::DataMapper mapper;
    auto const samples = visibleSamples(mapper);
    LabOverviewView view;
    for (auto const& sample : samples | std::views::values) {
        switch (static_cast<SampleState>(sample.state.Value())) {
            case SampleState::Registered:
                ++view.registered;
                break;
            case SampleState::Received:
                ++view.received;
                break;
            case SampleState::InProgress:
                ++view.inProgress;
                break;
            case SampleState::ToBeVerified:
                ++view.toBeVerified;
                break;
            case SampleState::Published:
            case SampleState::Rejected:
            default:
                break;
        }
    }
    for (auto const& result : mapper.Query<db::ResultRecord>()
                                  .Where(::Lightweight::FieldNameOf<&db::ResultRecord::outOfSpec>, "=", 1)
                                  .All()) {
        auto const sample = samples.find(static_cast<std::int64_t>(result.sample.Value()));
        // A published sample's finding was reported with it, so it is no longer work.
        if (sample != samples.end() &&
            static_cast<SampleState>(sample->second.state.Value()) != SampleState::Published) {
            ++view.outOfSpec;
        }
    }
    return view;
}

ControlChartView LabOverviewModel::execute(const GetControlChart& action) {
    if (!action.validate()) {
        throw ValidationError{"GetControlChart: an analysis is required"};
    }
    Lightweight::DataMapper mapper;
    auto const analysis = mapper.Query<db::AnalysisRecord>()
                              .Where(::Lightweight::FieldNameOf<&db::AnalysisRecord::id>, "=", *action.analysisId)
                              .First();
    auto const versions =
        mapper.Query<db::AnalysisVersionRecord>()
            .Where(::Lightweight::FieldNameOf<&db::AnalysisVersionRecord::analysis>, "=", *action.analysisId)
            .All();
    if (!analysis.has_value() || versions.empty()) {
        throw NotFound{"GetControlChart: no such analysis"};
    }
    std::vector<std::int64_t> versionIds;
    versionIds.reserve(versions.size());
    for (auto const& version : versions) {
        versionIds.push_back(static_cast<std::int64_t>(version.id.Value()));
    }
    auto const& current = *std::ranges::max_element(
        versions, {}, [](db::AnalysisVersionRecord const& version) { return version.version.Value(); });
    int const places = current.decimalPlaces.Value();
    ControlChartView view{
        .name = std::string{analysis->name.Value().ToStringView()},
        .specLow = concentrationOf(current.specLowNum.Value(), current.specLowDen.Value(), places),
        .specHigh = concentrationOf(current.specHighNum.Value(), current.specHighDen.Value(), places),
        .points = {}};

    auto const samples = visibleSamples(mapper);
    auto rows = mapper.Query<db::ResultRecord>()
                    .WhereIn(::Lightweight::FieldNameOf<&db::ResultRecord::analysisVersion>, versionIds)
                    .All();
    std::erase_if(rows, [&samples](db::ResultRecord const& row) {
        return static_cast<ResultQualifier>(row.qualifier.Value()) != ResultQualifier::Measured ||
               !samples.contains(static_cast<std::int64_t>(row.sample.Value()));
    });
    std::ranges::sort(rows, {},
                      [](db::ResultRecord const& row) { return std::tuple{row.capturedAt.Value(), row.id.Value()}; });
    std::size_t const first = rows.size() > kControlChartPoints ? rows.size() - kControlChartPoints : 0;
    for (std::size_t at = first; at < rows.size(); ++at) {
        auto const& row = rows.at(at);
        view.points.push_back(ControlChartPoint{
            .resultId = ResultId{static_cast<std::int64_t>(row.id.Value())},
            .reference =
                std::string{
                    samples.at(static_cast<std::int64_t>(row.sample.Value())).reference.Value().ToStringView()},
            .value = concentrationOf(row.valueNum.Value(), row.valueDen.Value(), row.valueDp.Value()),
            .outOfSpec = row.outOfSpec.Value() != 0,
            .capturedAt = timestampFromMillis(row.capturedAt.Value())});
    }
    return view;
}

// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace lims

// The registrars are compiled here, once, rather than in every translation unit that includes the header.
// The registration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_REGISTER_MODEL_SOURCE(lims::LabOverviewModel)
BRIDGE_REGISTER_ACTION_SOURCE(lims::LabOverviewModel, lims::GetLabOverview)
BRIDGE_REGISTER_ACTION_SOURCE(lims::LabOverviewModel, lims::GetControlChart)
// NOLINTEND(misc-const-correctness)
