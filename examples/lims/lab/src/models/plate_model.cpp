// SPDX-License-Identifier: Apache-2.0
#include "lims/lab/models/plate_model.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "lims/lab/core/plate_template.hpp"
#include "lims/lab/core/refusal_codes.hpp"
#include "lims/lab/db/lims_entity.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/core/model_support.hpp"
#include "lims/org/db/write_transaction.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims {

namespace {

[[nodiscard]] std::optional<db::PlateRecord> plateRow(Lightweight::DataMapper& mapper, std::int64_t plate) {
    return mapper.Query<db::PlateRecord>().Where(::Lightweight::FieldNameOf<&db::PlateRecord::id>, "=", plate).First();
}

[[nodiscard]] std::vector<db::PlateWellRecord> wellRows(Lightweight::DataMapper& mapper, std::int64_t plate) {
    return mapper.Query<db::PlateWellRecord>()
        .Where(::Lightweight::FieldNameOf<&db::PlateWellRecord::plateId>, "=", plate)
        .All();
}

// The samples with these ids, by id.
[[nodiscard]] std::map<std::int64_t, db::SampleRecord> samplesById(Lightweight::DataMapper& mapper,
                                                                   std::vector<std::int64_t> const& ids) {
    std::map<std::int64_t, db::SampleRecord> found;
    if (ids.empty()) {
        return found;
    }
    for (auto const& row :
         mapper.Query<db::SampleRecord>().WhereIn(::Lightweight::FieldNameOf<&db::SampleRecord::id>, ids).All()) {
        found.emplace(static_cast<std::int64_t>(row.id.Value()), row);
    }
    return found;
}

[[nodiscard]] PlateView viewOf(Lightweight::DataMapper& mapper, db::PlateRecord const& row) {
    auto const plateId = static_cast<std::int64_t>(row.id.Value());
    PlateView view{.id = PlateId{plateId},
                   .siteId = SiteId{row.siteId.Value()},
                   .code = std::format("PL-{:04}", plateId),
                   .assay = std::string{row.assay.Value().ToStringView()},
                   .version = row.version.Value(),
                   .savedBy = std::string{row.savedBy.Value().ToStringView()},
                   .savedAt = timestampFromMillis(row.savedAt.Value()),
                   .wells = {}};
    auto const wells = wellRows(mapper, plateId);
    std::vector<std::int64_t> sampleIds;
    sampleIds.reserve(wells.size());
    for (auto const& well : wells) {
        sampleIds.push_back(well.sampleId.Value());
    }
    auto const samples = samplesById(mapper, sampleIds);
    view.wells.reserve(wells.size());
    for (auto const& well : wells) {
        auto const sample = samples.find(well.sampleId.Value());
        view.wells.push_back(PlateWellView{
            .well = std::string{well.well.Value().ToStringView()},
            .sampleId = SampleId{well.sampleId.Value()},
            .reference = sample == samples.end() ? std::string{}
                                                 : std::string{sample->second.reference.Value().ToStringView()}});
    }
    std::ranges::sort(view.wells, {}, [](PlateWellView const& well) {
        return plate::parseWell(well.well).value_or(plate::WellPosition{}).index();
    });
    return view;
}

// Moves the plate one version on, if it is still at the version the layout was edited from, and answers it.
[[nodiscard]] db::PlateRecord claimVersion(Lightweight::DataMapper& mapper, SavePlateLayout const& action) {
    Lightweight::SqlStatement statement{mapper.Connection()};
    std::string const sql = std::format("UPDATE lims_plates SET version = version + 1 WHERE id = {} AND version = {}",
                                        *action.plateId, action.baseVersion);
    bool const claimed = statement.ExecuteDirect(sql).NumRowsAffected() == 1U;
    auto const row = plateRow(mapper, *action.plateId);
    if (!row.has_value()) {
        throw NotFound{"SavePlateLayout: no such plate"};
    }
    if (!claimed) {
        throw Conflict{std::string{kPlateChanged},
                       {{.name = "savedBy", .value = OrgModel::displayNameOf(row->savedBy.Value().ToStringView())}},
                       "SavePlateLayout: the plate was saved after the version this layout was edited from"};
    }
    return *row;
}

// Refuses a sample that is new to the plate and is not being worked at its site.
void requireAvailable(Lightweight::DataMapper& mapper, db::PlateRecord const& row, SavePlateLayout const& action) {
    std::set<std::int64_t> kept;
    for (auto const& well : wellRows(mapper, *action.plateId)) {
        kept.insert(well.sampleId.Value());
    }
    std::vector<std::int64_t> added;
    for (PlatePlacement const& placement : action.placements) {
        if (!kept.contains(*placement.sampleId)) {
            added.push_back(*placement.sampleId);
        }
    }
    auto const samples = samplesById(mapper, added);
    for (PlatePlacement const& placement : action.placements) {
        if (kept.contains(*placement.sampleId)) {
            continue;
        }
        auto const sample = samples.find(*placement.sampleId);
        if (sample == samples.end() || sample->second.siteId.Value() != row.siteId.Value() ||
            static_cast<SampleState>(sample->second.state.Value()) != SampleState::InProgress) {
            throw Conflict{
                std::string{kPlateSampleUnavailable},
                {{.name = "well", .value = placement.well}},
                "SavePlateLayout: the sample in " + placement.well + " is not in progress at the plate's site"};
        }
    }
}

}  // namespace

// Action handlers: the registry calls each on the instance, like every other.
// NOLINTBEGIN(readability-convert-member-functions-to-static)

PlateView PlateModel::execute(const CreatePlate& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"CreatePlate: a site and an assay of 1 to 128 bytes are required"};
    }
    Lightweight::DataMapper mapper;
    db::PlateRecord row;
    row.siteId = *action.siteId;
    row.assay = Lightweight::SqlAnsiString<128>{action.assay};
    row.version = 1;
    row.savedBy = Lightweight::SqlAnsiString<64>{currentPrincipal()};
    row.savedAt = nowMillis();
    mapper.Create(row);
    return viewOf(mapper, row);
}

PlateView PlateModel::execute(const SavePlateLayout& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"SavePlateLayout: a plate, its version and one sample per sample well are required"};
    }
    WriteTransaction transaction;
    auto& mapper = transaction.mapper;
    auto row = claimVersion(mapper, action);
    requireAvailable(mapper, row, action);
    mapper.Query<db::PlateWellRecord>()
        .Where(::Lightweight::FieldNameOf<&db::PlateWellRecord::plateId>, "=", *action.plateId)
        .Delete();
    for (PlatePlacement const& placement : action.placements) {
        db::PlateWellRecord well;
        well.plateId = *action.plateId;
        well.well = Lightweight::SqlAnsiString<4>{placement.well};
        well.sampleId = *placement.sampleId;
        mapper.Create(well);
    }
    row.savedBy = Lightweight::SqlAnsiString<64>{currentPrincipal()};
    row.savedAt = nowMillis();
    mapper.Update(row);
    auto view = viewOf(mapper, row);
    transaction.commit();
    return view;
}

ListPlatesResult PlateModel::execute(const ListPlates& action) {
    static_cast<void>(action);
    std::vector<std::int64_t> sites;
    for (SiteId const site : OrgModel::visibleSites(currentPrincipal())) {
        sites.push_back(*site);
    }
    ListPlatesResult result;
    if (sites.empty()) {
        return result;
    }
    Lightweight::DataMapper mapper;
    auto rows =
        mapper.Query<db::PlateRecord>().WhereIn(::Lightweight::FieldNameOf<&db::PlateRecord::siteId>, sites).All();
    std::ranges::sort(rows, std::ranges::greater{}, [](db::PlateRecord const& row) { return row.id.Value(); });
    result.plates.reserve(rows.size());
    for (auto const& row : rows) {
        result.plates.push_back(viewOf(mapper, row));
    }
    return result;
}

PlateView PlateModel::execute(const GetPlate& action) {
    if (!action.validate()) {
        throw ValidationError{"GetPlate: a plate is required"};
    }
    Lightweight::DataMapper mapper;
    auto const row = plateRow(mapper, *action.plateId);
    auto const sites = OrgModel::visibleSites(currentPrincipal());
    // A plate the caller cannot see reads as one that does not exist.
    if (!row.has_value() || std::ranges::find(sites, SiteId{row->siteId.Value()}) == sites.end()) {
        throw NotFound{"GetPlate: no such plate"};
    }
    return viewOf(mapper, *row);
}

// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace lims

// The registrars are compiled here, once, rather than in every translation unit that includes the header.
// The registration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_REGISTER_MODEL_SOURCE(lims::PlateModel)
BRIDGE_REGISTER_ACTION_SOURCE(lims::PlateModel, lims::CreatePlate)
BRIDGE_REGISTER_ACTION_SOURCE(lims::PlateModel, lims::SavePlateLayout)
BRIDGE_REGISTER_ACTION_SOURCE(lims::PlateModel, lims::ListPlates)
BRIDGE_REGISTER_ACTION_SOURCE(lims::PlateModel, lims::GetPlate)
// NOLINTEND(misc-const-correctness)
