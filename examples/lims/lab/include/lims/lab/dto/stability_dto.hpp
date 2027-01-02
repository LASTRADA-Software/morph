// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/core/records.hpp>
#include <morph/util/datetime.hpp>
#include <string>
#include <vector>

#include "lims/lab/core/types.hpp"
#include "lims/org/authorization/declared_guard.hpp"
#include "lims/org/core/money.hpp"
#include "lims/org/core/types.hpp"

/// @file
/// Stability studies: a product's lot stored under conditions, with containers pulled and tested at planned months.
/// One action creates the whole study, its pulls and its tests, so a wizard's steps store nothing until the last.

namespace lims {

/// @brief A storage condition of a study, as ICH Q1A names them.
enum class StorageCondition : std::uint8_t {
    LongTerm,      ///< 25 °C and 60 % relative humidity.
    Intermediate,  ///< 30 °C and 65 % relative humidity.
    Accelerated,   ///< 40 °C and 75 % relative humidity.
    Refrigerated,  ///< 5 °C.
};

/// @brief When a study runs one of its tests.
enum class StabilityTestTiming : std::uint8_t {
    EveryPull,     ///< At every pull.
    FirstAndLast,  ///< At the first and the last pull only.
};

/// @brief The months after its start a study may pull at; 0 is the start itself.
inline constexpr std::array<std::int64_t, 9> kStabilityMonths{0, 1, 3, 6, 9, 12, 18, 24, 36};
/// @brief The storage conditions there are, and so the most one study has.
inline constexpr std::size_t kStorageConditionCount = 4;
/// @brief The most tests one study runs.
inline constexpr std::size_t kMaxStabilityTests = 32;
/// @brief The most containers a study sets aside, and the most one pull takes.
inline constexpr std::int64_t kMaxStabilityContainers = 1'000'000;
/// @brief The longest product name, in bytes.
inline constexpr std::size_t kMaxProductBytes = 128;
/// @brief The longest lot name, in bytes.
inline constexpr std::size_t kMaxLotBytes = 64;

/// @brief One condition of a study and the months it is pulled at.
struct StabilityConditionPlan {
    /// @brief The condition.
    StorageCondition condition = StorageCondition::LongTerm;
    /// @brief The months, each of `kStabilityMonths`, once each.
    std::vector<std::int64_t> months;
};

/// @brief One test of a study.
struct StabilityTestPlan {
    /// @brief The analysis.
    AnalysisId analysisId;
    /// @brief When it runs.
    StabilityTestTiming timing = StabilityTestTiming::EveryPull;
};

/// @brief One stability study.
struct StabilityStudyView {
    /// @brief The study's id.
    StabilityStudyId id;
    /// @brief The site it runs at.
    SiteId siteId;
    /// @brief The code it is known and signed by, `STB-` and its id.
    std::string code;
    /// @brief The product.
    std::string product;
    /// @brief The lot stored.
    std::string lot;
    /// @brief The study's start.
    ::morph::time::Timestamp startsOn;
    /// @brief The containers set aside for it.
    std::int64_t containersSetAside = 0;
    /// @brief The containers each pull takes.
    std::int64_t containersPerPull = 0;
    /// @brief Who created it.
    std::string createdBy;
    /// @brief When.
    ::morph::time::Timestamp createdAt;
    /// @brief How many pulls it plans.
    std::int64_t pulls = 0;
    /// @brief How many of them were taken.
    std::int64_t pullsTaken = 0;
    /// @brief When the earliest pull not yet taken is due; empty once all are taken.
    ::morph::time::Timestamp nextPullAt;
    /// @brief The tests.
    std::vector<StabilityTestPlan> tests;
};

/// @brief One planned pull of a study.
struct StabilityPullView {
    /// @brief The pull's id.
    StabilityPullId id;
    /// @brief The study.
    StabilityStudyId studyId;
    /// @brief The condition the containers are stored under.
    StorageCondition condition = StorageCondition::LongTerm;
    /// @brief Months after the study's start.
    std::int64_t month = 0;
    /// @brief The day it is due.
    ::morph::time::Timestamp dueAt;
    /// @brief Who took it; empty while it is still to be taken.
    std::string takenBy;
    /// @brief When it was taken; empty while it is still to be taken.
    ::morph::time::Timestamp takenAt;
};

/// @brief Creates a study with its pulls and its tests, all or nothing.
///
/// Refused with `lims.stability.containers` when its pulls take more containers than are set aside.
struct CreateStabilityStudy {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The site.
    SiteId siteId;
    /// @brief The product.
    std::string product;
    /// @brief The lot.
    std::string lot;
    /// @brief The study's start, month 0.
    ::morph::time::Timestamp startsOn;
    /// @brief The containers set aside for it.
    Count containersSetAside;
    /// @brief The containers each pull takes.
    Count containersPerPull;
    /// @brief The conditions, each once.
    std::vector<StabilityConditionPlan> conditions;
    /// @brief The tests, each analysis once.
    std::vector<StabilityTestPlan> tests;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the study is well-formed.
    /// @return `true` when every field is given within its bounds, every condition is named once with at least one
    ///         month of `kStabilityMonths` and no month twice, and at least one test names an analysis, each once.
    [[nodiscard]] bool validate() const;
};

/// @brief Records that the caller took a pull now.
struct RecordStabilityPull {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The pull.
    StabilityPullId pullId;

    /// @brief Whether a pull is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return pullId.hasValue(); }
};

/// @brief Lists the studies of the sites the caller can see, newest first.
struct ListStabilityStudies {
    /// @brief Always ready: the listing takes no arguments.
    /// @return `true`.
    [[nodiscard]] static bool validate() noexcept { return true; }
};

/// @brief The studies.
struct ListStabilityStudiesResult {
    /// @brief The studies, newest first.
    std::vector<StabilityStudyView> studies;
};

/// @brief Lists a study's pulls.
struct ListStabilityPulls {
    /// @brief The study.
    StabilityStudyId studyId;

    /// @brief Whether a study is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return studyId.hasValue(); }
};

/// @brief A study's pulls.
struct ListStabilityPullsResult {
    /// @brief The pulls, by due day and then by condition.
    std::vector<StabilityPullView> pulls;
};

}  // namespace lims

/// @brief Reflects `StorageCondition` as its enumerator name.
template <>
struct glz::meta<lims::StorageCondition> {
    using enum lims::StorageCondition;

    /// @brief The enumerator ⇄ name mapping glaze reads and writes.
    static constexpr auto value = glz::enumerate(LongTerm, Intermediate, Accelerated, Refrigerated);
};

/// @brief Reflects `StabilityTestTiming` as its enumerator name.
template <>
struct glz::meta<lims::StabilityTestTiming> {
    using enum lims::StabilityTestTiming;

    /// @brief The enumerator ⇄ name mapping glaze reads and writes.
    static constexpr auto value = glz::enumerate(EveryPull, FirstAndLast);
};

BRIDGE_REGISTER_RECORD(lims::StabilityStudyView, "Lims_StabilityStudy")
BRIDGE_REGISTER_RECORD(lims::StabilityPullView, "Lims_StabilityPull")
