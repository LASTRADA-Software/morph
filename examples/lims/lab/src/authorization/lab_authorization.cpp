// SPDX-License-Identifier: Apache-2.0
#include "lims/lab/authorization/lab_authorization.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <cstdint>
#include <vector>

#include "lims/lab/db/lims_entity.hpp"

namespace lims {

namespace {

/// @brief The result row @p result names.
/// @param mapper The open mapper.
/// @param result The result.
/// @return Its row, at most one.
[[nodiscard]] std::vector<db::ResultRecord> resultRows(Lightweight::DataMapper& mapper, ResultId result) {
    if (!result.hasValue()) {
        return {};
    }
    return mapper.Query<db::ResultRecord>()
        .Where(::Lightweight::FieldNameOf<&db::ResultRecord::id>, "=", *result)
        .All();
}

}  // namespace

Scope siteScopeOfSample(SampleId sample) {
    if (!sample.hasValue()) {
        return Scope{SiteId{}};
    }
    Lightweight::DataMapper mapper;
    auto const samples =
        mapper.Query<db::SampleRecord>().Where(::Lightweight::FieldNameOf<&db::SampleRecord::id>, "=", *sample).All();
    return samples.empty() ? Scope{SiteId{}} : Scope{SiteId::fromOptional(samples.front().siteId.Value())};
}

Scope siteScopeOfInstrument(InstrumentId instrument) {
    if (!instrument.hasValue()) {
        return Scope{SiteId{}};
    }
    Lightweight::DataMapper mapper;
    auto const row = mapper.Query<db::InstrumentRecord>()
                         .Where(::Lightweight::FieldNameOf<&db::InstrumentRecord::id>, "=", *instrument)
                         .First();
    return Scope{row.has_value() ? SiteId{row->siteId.Value()} : SiteId{}};
}

Scope siteScopeOfPlate(PlateId plate) {
    if (!plate.hasValue()) {
        return Scope{SiteId{}};
    }
    Lightweight::DataMapper mapper;
    auto const row =
        mapper.Query<db::PlateRecord>().Where(::Lightweight::FieldNameOf<&db::PlateRecord::id>, "=", *plate).First();
    return Scope{row.has_value() ? SiteId{row->siteId.Value()} : SiteId{}};
}

Scope siteScopeOfPull(StabilityPullId pull) {
    if (!pull.hasValue()) {
        return Scope{SiteId{}};
    }
    Lightweight::DataMapper mapper;
    auto const row = mapper.Query<db::StabilityPullRecord>()
                         .Where(::Lightweight::FieldNameOf<&db::StabilityPullRecord::id>, "=", *pull)
                         .First();
    if (!row.has_value()) {
        return Scope{SiteId{}};
    }
    auto const study = mapper.Query<db::StabilityStudyRecord>()
                           .Where(::Lightweight::FieldNameOf<&db::StabilityStudyRecord::id>, "=", row->studyId.Value())
                           .First();
    return Scope{study.has_value() ? SiteId{study->siteId.Value()} : SiteId{}};
}

Scope Authorization<ResolveConflict>::scopeOf(ResolveConflict const& action) {
    if (!action.conflictId.hasValue()) {
        return Scope{SiteId{}};
    }
    Lightweight::DataMapper mapper;
    auto const conflicts =
        mapper.Query<db::OfflineConflictRecord>()
            .Where(::Lightweight::FieldNameOf<&db::OfflineConflictRecord::id>, "=", *action.conflictId)
            .All();
    return conflicts.empty()
               ? Scope{SiteId{}}
               : siteScopeOfSample(SampleId{static_cast<std::int64_t>(conflicts.front().sample.Value())});
}

Scope Authorization<VerifyResult>::scopeOf(VerifyResult const& action) {
    Lightweight::DataMapper mapper;
    auto const results = resultRows(mapper, action.resultId);
    if (results.empty()) {
        return Scope{SiteId{}};
    }
    auto const samples = mapper.Query<db::SampleRecord>()
                             .Where(::Lightweight::FieldNameOf<&db::SampleRecord::id>, "=",
                                    static_cast<std::int64_t>(results.front().sample.Value()))
                             .All();
    return samples.empty() ? Scope{SiteId{}} : Scope{SiteId::fromOptional(samples.front().siteId.Value())};
}

std::optional<std::string> Authorization<VerifyResult>::firstPerformerOf(VerifyResult const& action) {
    Lightweight::DataMapper mapper;
    auto const results = resultRows(mapper, action.resultId);
    if (results.empty()) {
        return std::nullopt;
    }
    return std::string{results.front().capturedBy.Value().ToStringView()};
}

}  // namespace lims
