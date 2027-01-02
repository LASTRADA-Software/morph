// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <morph/client/source.hpp>
#include <morph/ui/view.hpp>
#include <morph/util/datetime.hpp>
#include <morph/util/rational.hpp>
#include <string>
#include <string_view>
#include <testkit/screen_harness.hpp>
#include <utility>

#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims_test_support.hpp"
#include "screen_test_support.hpp"

/// @file
/// What the lab screens' tests share: samples registered and moved along their lifecycle through `SampleModel`, the
/// state the model holds afterwards, and a row chosen in a screen's table.

namespace lims::screens::test {

/// @brief How far along its lifecycle `seedSample` takes a sample.
enum class Seeded : std::uint8_t {
    Registered,    ///< Registered only.
    Received,      ///< Received.
    InProgress,    ///< Work started.
    Captured,      ///< Work started and one result captured.
    ToBeVerified,  ///< One result captured and submitted for verification.
};

/// @brief A sample `seedSample` made, and the analysis version its result was captured against.
struct SeededSample {
    /// @brief The sample's id.
    std::int64_t id = 0;
    /// @brief The analysis version a result is captured against; 0 when none was defined.
    std::int64_t analysisVersionId = 0;
};

/// @brief Defines a nitrate analysis reported to three places, as `tech`.
/// @return The analysis version's id.
[[nodiscard]] inline std::int64_t defineNitrate() {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::AnalysisCatalogModel catalog;
    auto const nitrate =
        catalog.execute(lims::DefineAnalysis{.name = "Nitrate", .canonicalUnit = "mg_per_L", .decimalPlaces = 3});
    return *nitrate.versionId;
}

/// @brief Registers a sample at the seeded site as `tech` and moves it to @p until.
/// @param reference The sample's reference.
/// @param until How far it goes.
/// @param analysisVersionId The analysis version a result is captured against, for `Captured` and later.
/// @return The sample.
[[nodiscard]] inline SeededSample seedSample(std::string const& reference, Seeded until,
                                             std::int64_t analysisVersionId = 0) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::SampleModel model;
    auto const client = model.execute(lims::RegisterClient{.name = "Waterworks Ltd"});
    auto const sample = model.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = reference});
    if (until >= Seeded::Received) {
        model.execute(lims::ReceiveSample{});
    }
    if (until >= Seeded::InProgress) {
        model.execute(lims::StartWork{});
    }
    if (until >= Seeded::Captured) {
        model.execute(lims::CaptureConcentration{
            .analysisVersionId = lims::AnalysisVersionId{analysisVersionId},
            .value = lims::Concentration{morph::math::Rational{morph::math::Numerator{25}, morph::math::Denominator{2},
                                                               morph::math::DecimalPlaces{3}}},
        });
    }
    if (until >= Seeded::ToBeVerified) {
        model.execute(lims::SubmitForVerification{});
    }
    return SeededSample{.id = *sample.id, .analysisVersionId = analysisVersionId};
}

/// @brief A fresh instance attached to the sample, as @p principal: how the tests read what the model now holds.
/// @param sampleId The sample.
/// @param principal Who reads.
/// @return The sample as the model holds it.
[[nodiscard]] inline lims::SampleView storedSample(std::int64_t sampleId, std::string const& principal = "tech") {
    lims::test::ScopedPrincipal const scoped{principal};
    lims::SampleModel model;
    return model.execute(lims::OpenSample{.sampleId = lims::SampleId{sampleId}});
}

/// @brief Waits for the table with @p testId to list a row keyed @p key, then selects that row.
/// @param harness The harness the screen is mounted in.
/// @param testId The table's test id.
/// @param key The row's key.
/// @return Whether the row was listed and selected.
[[nodiscard]] inline bool chooseRow(morph::examples::testing::ScreenHarness& harness, std::string_view testId,
                                    std::int64_t key) {
    auto const table = harness.find("Table", testId);
    if (!table) {
        return false;
    }
    std::string const rowKey = std::to_string(key);
    bool const listed = harness.waitFor([&harness, &table, &rowKey] {
        for (int const row : harness.backend().children(*table)) {
            if (harness.backend().prop(row, "rowKey") == rowKey) {
                return true;
            }
        }
        return false;
    });
    if (!listed) {
        return false;
    }
    harness.backend().selectRows(*table, {morph::ui::Key{key}});
    return true;
}

/// @brief Waits until the button with @p testId is mounted and enabled, then clicks it.
/// @param harness The harness the screen is mounted in.
/// @param testId The button's test id.
/// @return Whether the button became enabled.
[[nodiscard]] inline bool clickWhenEnabled(morph::examples::testing::ScreenHarness& harness, std::string_view testId) {
    bool const enabled = harness.waitFor([&harness, testId] {
        auto const button = harness.find("Button", testId);
        return button.has_value() && harness.backend().prop(*button, "enabled") != "false";
    });
    if (enabled) {
        harness.click(testId);
    }
    return enabled;
}

/// @brief Mounts a lab screen in local mode, over the test's database.
/// @param screenId The screen.
/// @param user Who is signed in.
/// @param params The screen's params.
/// @param width The width class the window reports: `compact`, `medium` or `expanded`.
/// @return The harness.
[[nodiscard]] inline morph::examples::testing::ScreenHarness labScreen(std::string_view screenId,
                                                                       std::string user = "tech",
                                                                       morph::ui::ParamMap params = {},
                                                                       std::string width = "expanded") {
    return morph::examples::testing::ScreenHarness{limsApp(),
                                                   std::string{screenId},
                                                   morph::examples::testing::RigMode::Local,
                                                   std::move(params),
                                                   morph::client::LocalSetup{.db = {}, .user = std::move(user)},
                                                   std::move(width)};
}

/// @brief Waits for the select with @p testId to offer the option keyed @p key, then chooses it.
/// @param harness The harness the screen is mounted in.
/// @param testId The select's test id.
/// @param key The option's key, such as a record's id.
/// @return Whether the option was offered and chosen.
[[nodiscard]] inline bool chooseId(morph::examples::testing::ScreenHarness& harness, std::string_view testId,
                                   std::int64_t key) {
    bool const offered = harness.waitFor([&harness, testId, key] {
        return prop(harness, "Select", testId, "options").contains(std::to_string(key) + ":");
    });
    if (offered) {
        harness.backend().choose(harness.find("Select", testId).value(), morph::ui::Key{key});
    }
    return offered;
}

/// @brief Enters @p value in the date field with @p testId.
/// @param harness The harness the screen is mounted in.
/// @param testId The field's test id.
/// @param value The instant.
/// @throws std::bad_optional_access when no such field is mounted.
inline void enterDate(morph::examples::testing::ScreenHarness& harness, std::string_view testId,
                      morph::time::Timestamp value) {
    harness.backend().setDateTime(harness.find("DateTimeInput", testId).value(), value);
}

}  // namespace lims::screens::test
