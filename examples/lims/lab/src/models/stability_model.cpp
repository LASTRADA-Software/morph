// SPDX-License-Identifier: Apache-2.0
#include "lims/lab/models/stability_model.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "lims/lab/core/refusal_codes.hpp"
#include "lims/lab/db/lims_entity.hpp"
#include "lims/org/core/calendar.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/core/model_support.hpp"
#include "lims/org/db/write_transaction.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims {

namespace {

// The same time of day @p months calendar months after @p start; a day the month does not have is its last.
[[nodiscard]] std::int64_t monthsAfter(::morph::time::Timestamp const& start, std::int64_t months) {
    using std::chrono::days;
    using std::chrono::milliseconds;
    std::chrono::sys_time<milliseconds> const instant{milliseconds{millisOf(start)}};
    auto const midnight = std::chrono::floor<days>(instant);
    std::chrono::year_month_day day{midnight};
    day += std::chrono::months{months};
    if (!day.ok()) {
        day = day.year() / day.month() / std::chrono::last;
    }
    return (std::chrono::sys_days{day} + (instant - midnight)).time_since_epoch().count();
}

[[nodiscard]] std::vector<db::StabilityPullRecord> pullRows(Lightweight::DataMapper& mapper, std::int64_t study) {
    return mapper.Query<db::StabilityPullRecord>()
        .Where(::Lightweight::FieldNameOf<&db::StabilityPullRecord::studyId>, "=", study)
        .All();
}

[[nodiscard]] std::optional<db::StabilityPullRecord> pullRow(Lightweight::DataMapper& mapper, std::int64_t pull) {
    return mapper.Query<db::StabilityPullRecord>()
        .Where(::Lightweight::FieldNameOf<&db::StabilityPullRecord::id>, "=", pull)
        .First();
}

[[nodiscard]] StabilityPullView toView(db::StabilityPullRecord const& row) {
    std::int64_t const taken = row.takenAt.Value();
    return StabilityPullView{.id = StabilityPullId{static_cast<std::int64_t>(row.id.Value())},
                             .studyId = StabilityStudyId{row.studyId.Value()},
                             .condition = static_cast<StorageCondition>(row.condition.Value()),
                             .month = row.month.Value(),
                             .dueAt = timestampFromMillis(row.dueAt.Value()),
                             .takenBy = std::string{row.takenBy.Value().ToStringView()},
                             .takenAt = taken == 0 ? ::morph::time::Timestamp{} : timestampFromMillis(taken)};
}

[[nodiscard]] StabilityStudyView viewOf(Lightweight::DataMapper& mapper, db::StabilityStudyRecord const& row) {
    auto const studyId = static_cast<std::int64_t>(row.id.Value());
    StabilityStudyView view{.id = StabilityStudyId{studyId},
                            .siteId = SiteId{row.siteId.Value()},
                            .code = std::format("STB-{:04}", studyId),
                            .product = std::string{row.product.Value().ToStringView()},
                            .lot = std::string{row.lot.Value().ToStringView()},
                            .startsOn = timestampFromMillis(row.startsOn.Value()),
                            .containersSetAside = row.containersSetAside.Value(),
                            .containersPerPull = row.containersPerPull.Value(),
                            .createdBy = std::string{row.createdBy.Value().ToStringView()},
                            .createdAt = timestampFromMillis(row.createdAt.Value()),
                            .pulls = 0,
                            .pullsTaken = 0,
                            .nextPullAt = {},
                            .tests = {}};
    std::optional<std::int64_t> next;
    for (auto const& pull : pullRows(mapper, studyId)) {
        ++view.pulls;
        if (pull.takenAt.Value() != 0) {
            ++view.pullsTaken;
        } else {
            next = std::min(next.value_or(pull.dueAt.Value()), pull.dueAt.Value());
        }
    }
    if (next.has_value()) {
        view.nextPullAt = timestampFromMillis(*next);
    }
    for (auto const& test : mapper.Query<db::StabilityTestRecord>()
                                .Where(::Lightweight::FieldNameOf<&db::StabilityTestRecord::studyId>, "=", studyId)
                                .All()) {
        view.tests.push_back(StabilityTestPlan{.analysisId = AnalysisId{test.analysisId.Value()},
                                               .timing = static_cast<StabilityTestTiming>(test.timing.Value())});
    }
    return view;
}

// Each test's analysis must exist: the foreign key would refuse an unknown one, but as a database failure.
void requireAnalyses(Lightweight::DataMapper& mapper, std::vector<StabilityTestPlan> const& tests) {
    std::vector<std::int64_t> ids;
    ids.reserve(tests.size());
    for (StabilityTestPlan const& test : tests) {
        ids.push_back(*test.analysisId);
    }
    auto const found =
        mapper.Query<db::AnalysisRecord>().WhereIn(::Lightweight::FieldNameOf<&db::AnalysisRecord::id>, ids).All();
    if (found.size() != ids.size()) {
        throw NotFound{"CreateStabilityStudy: a test names an analysis that does not exist"};
    }
}

[[nodiscard]] bool plansAreValid(std::vector<StabilityConditionPlan> const& conditions) {
    std::set<StorageCondition> named;
    for (StabilityConditionPlan const& plan : conditions) {
        std::set<std::int64_t> months;
        for (std::int64_t const month : plan.months) {
            if (std::ranges::find(kStabilityMonths, month) == kStabilityMonths.end() || !months.insert(month).second) {
                return false;
            }
        }
        if (months.empty() || !named.insert(plan.condition).second) {
            return false;
        }
    }
    return !named.empty();
}

[[nodiscard]] bool testsAreValid(std::vector<StabilityTestPlan> const& tests) {
    std::set<std::int64_t> named;
    for (StabilityTestPlan const& test : tests) {
        if (!test.analysisId.hasValue() || !named.insert(*test.analysisId).second) {
            return false;
        }
    }
    return !named.empty() && named.size() <= kMaxStabilityTests;
}

}  // namespace

bool CreateStabilityStudy::validate() const {
    auto const inRange = [](Count const& count) {
        return count.hasValue() && (*count).denominator == 1 && (*count).numerator >= 1 &&
               (*count).numerator <= kMaxStabilityContainers;
    };
    return siteId.hasValue() && !product.empty() && product.size() <= kMaxProductBytes && !lot.empty() &&
           lot.size() <= kMaxLotBytes && startsOn.hasValue() && inRange(containersSetAside) &&
           inRange(containersPerPull) && plansAreValid(conditions) && testsAreValid(tests);
}

// Action handlers: the registry calls each on the instance, like every other.
// NOLINTBEGIN(readability-convert-member-functions-to-static)

StabilityStudyView StabilityModel::execute(const CreateStabilityStudy& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{
            "CreateStabilityStudy: a site, product, lot, start, containers, conditions with their "
            "months and tests are required"};
    }
    std::int64_t pulls = 0;
    for (StabilityConditionPlan const& plan : action.conditions) {
        pulls += static_cast<std::int64_t>(plan.months.size());
    }
    // At most 36 pulls of a million containers each, far inside the range of the product.
    std::int64_t const perPull = (*action.containersPerPull).numerator;
    std::int64_t const setAside = (*action.containersSetAside).numerator;
    std::int64_t const needed = pulls * perPull;
    if (needed > setAside) {
        throw ValidationError{std::string{kStabilityContainers},
                              {{.name = "needed", .value = std::to_string(needed)},
                               {.name = "setAside", .value = std::to_string(setAside)}},
                              "CreateStabilityStudy: the pulls take more containers than are set aside"};
    }
    {
        // Read outside the transaction, so that the transaction's first statement is its insert. No action deletes an
        // analysis, so the answer holds.
        Lightweight::DataMapper reader;
        requireAnalyses(reader, action.tests);
    }
    WriteTransaction transaction;
    auto& mapper = transaction.mapper;
    db::StabilityStudyRecord study;
    study.siteId = *action.siteId;
    study.product = Lightweight::SqlAnsiString<128>{action.product};
    study.lot = Lightweight::SqlAnsiString<64>{action.lot};
    study.startsOn = millisOf(action.startsOn);
    study.containersSetAside = static_cast<int>(setAside);
    study.containersPerPull = static_cast<int>(perPull);
    study.createdBy = Lightweight::SqlAnsiString<64>{currentPrincipal()};
    study.createdAt = nowMillis();
    mapper.Create(study);
    auto const studyId = static_cast<std::int64_t>(study.id.Value());
    for (StabilityConditionPlan const& plan : action.conditions) {
        for (std::int64_t const month : plan.months) {
            db::StabilityPullRecord pull;
            pull.studyId = studyId;
            pull.condition = static_cast<int>(plan.condition);
            pull.month = static_cast<int>(month);
            pull.dueAt = monthsAfter(action.startsOn, month);
            mapper.Create(pull);
        }
    }
    for (StabilityTestPlan const& plan : action.tests) {
        db::StabilityTestRecord test;
        test.studyId = studyId;
        test.analysisId = *plan.analysisId;
        test.timing = static_cast<int>(plan.timing);
        mapper.Create(test);
    }
    auto view = viewOf(mapper, study);
    transaction.commit();
    return view;
}

StabilityPullView StabilityModel::execute(const RecordStabilityPull& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"RecordStabilityPull: a pull is required"};
    }
    WriteTransaction transaction;
    auto& mapper = transaction.mapper;
    // Claims the pull only while nobody has: of two people recording it at once, one took it.
    Lightweight::SqlStatement statement{mapper.Connection()};
    bool const claimed =
        statement
            .ExecuteDirect(std::format("UPDATE lims_stability_pulls SET taken_at = {} WHERE id = {} AND taken_at = 0",
                                       nowMillis(), *action.pullId))
            .NumRowsAffected() == 1U;
    auto row = pullRow(mapper, *action.pullId);
    if (!row.has_value()) {
        throw NotFound{"RecordStabilityPull: no such pull"};
    }
    if (!claimed) {
        throw IllegalTransition{"RecordStabilityPull: the pull was taken already"};
    }
    row->takenBy = Lightweight::SqlAnsiString<64>{currentPrincipal()};
    mapper.Update(*row);
    transaction.commit();
    return toView(*row);
}

ListStabilityStudiesResult StabilityModel::execute(const ListStabilityStudies& action) {
    static_cast<void>(action);
    std::vector<std::int64_t> sites;
    for (SiteId const site : OrgModel::visibleSites(currentPrincipal())) {
        sites.push_back(*site);
    }
    ListStabilityStudiesResult result;
    if (sites.empty()) {
        return result;
    }
    Lightweight::DataMapper mapper;
    auto rows = mapper.Query<db::StabilityStudyRecord>()
                    .WhereIn(::Lightweight::FieldNameOf<&db::StabilityStudyRecord::siteId>, sites)
                    .All();
    std::ranges::sort(rows, std::ranges::greater{},
                      [](db::StabilityStudyRecord const& row) { return row.id.Value(); });
    result.studies.reserve(rows.size());
    for (auto const& row : rows) {
        result.studies.push_back(viewOf(mapper, row));
    }
    return result;
}

ListStabilityPullsResult StabilityModel::execute(const ListStabilityPulls& action) {
    if (!action.validate()) {
        throw ValidationError{"ListStabilityPulls: a study is required"};
    }
    Lightweight::DataMapper mapper;
    auto const study = mapper.Query<db::StabilityStudyRecord>()
                           .Where(::Lightweight::FieldNameOf<&db::StabilityStudyRecord::id>, "=", *action.studyId)
                           .First();
    auto const sites = OrgModel::visibleSites(currentPrincipal());
    // A study the caller cannot see reads as one that does not exist.
    if (!study.has_value() || std::ranges::find(sites, SiteId{study->siteId.Value()}) == sites.end()) {
        throw NotFound{"ListStabilityPulls: no such study"};
    }
    auto rows = pullRows(mapper, *action.studyId);
    std::ranges::sort(rows, {}, [](db::StabilityPullRecord const& row) {
        return std::tuple{row.dueAt.Value(), row.condition.Value()};
    });
    ListStabilityPullsResult result;
    result.pulls.reserve(rows.size());
    for (auto const& row : rows) {
        result.pulls.push_back(toView(row));
    }
    return result;
}

// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace lims

// The registrars are compiled here, once, rather than in every translation unit that includes the header.
// The registration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_REGISTER_MODEL_SOURCE(lims::StabilityModel)
BRIDGE_REGISTER_ACTION_SOURCE(lims::StabilityModel, lims::CreateStabilityStudy)
BRIDGE_REGISTER_ACTION_SOURCE(lims::StabilityModel, lims::RecordStabilityPull)
BRIDGE_REGISTER_ACTION_SOURCE(lims::StabilityModel, lims::ListStabilityStudies)
BRIDGE_REGISTER_ACTION_SOURCE(lims::StabilityModel, lims::ListStabilityPulls)
// NOLINTEND(misc-const-correctness)
