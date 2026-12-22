// SPDX-License-Identifier: Apache-2.0
#pragma once

// First, ahead of every header that brings view.hpp: GCC's -Wshadow reports value.hpp's enumerator `Type::Key` when
// view.hpp's `ui::Key` was declared before it.
// clang-format off
#include <morph/ui/value.hpp>
// clang-format on

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <testkit/screen_harness.hpp>
#include <utility>
#include <vector>

#include "lims_test_support.hpp"
#include "screen_test_support.hpp"

/// @file
/// Mounts one stub screen of lims at a width class, on `RecordingBackend`, in local mode: what every
/// stub screen's test starts from.

namespace lims::screens::stub::testing {

/// @brief The two width classes every stub screen draws.
inline constexpr std::array<std::string_view, 2> kWidths{"compact", "expanded"};

/// @brief One stub screen, mounted at a width class and driven by test id, over a fresh test database: the shell
///        reads the signed-in person and their companies from it. One lives at a time, since each empties it.
class StubScreen : private lims::test::LabFixture, public morph::examples::testing::ScreenHarness {
public:
    /// @brief Mounts @p screenId as the client would on a window of the width class @p width.
    /// @param screenId The screen's id.
    /// @param width    `compact`, `medium` or `expanded`: the class the backend reports, which the shell hands to the
    ///                 screen as `{"env": "widthClass"}`.
    StubScreen(std::string_view screenId, std::string_view width)
        : ScreenHarness{lims::screens::test::limsApp(),
                        std::string{screenId},
                        morph::examples::testing::RigMode::Local,
                        {},
                        morph::client::LocalSetup{.db = {}, .user = "tech"},
                        std::string{width}} {
        settle();
    }

    /// @brief Whether a widget of @p kind with @p testId is mounted and not hidden itself.
    /// @param kind   The widget kind, as `RecordingBackend` names it.
    /// @param testId The test id.
    /// @return Whether it is.
    [[nodiscard]] bool shows(std::string_view kind, std::string_view testId) {
        auto const found = find(kind, testId);
        return found.has_value() && backend().prop(*found, "visible") != "false";
    }

    /// @brief A property of the widget of @p kind with @p testId.
    /// @param kind   The widget kind.
    /// @param testId The test id.
    /// @param name   The property.
    /// @return Its formatted value, or nothing when no such widget is mounted.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the widget's kind, its test id, then the property.
    [[nodiscard]] std::optional<std::string> prop(std::string_view kind, std::string_view testId,
                                                  std::string_view name) {
        auto const found = find(kind, testId);
        if (!found) {
            return std::nullopt;
        }
        return backend().prop(*found, name);
    }

    /// @brief The widgets of @p kind the screen made: every one but the shell frame's own, whose test ids start with
    ///        `shell_`.
    /// @param kind The widget kind.
    /// @return Their handles.
    [[nodiscard]] std::vector<int> screenWidgets(std::string_view kind) {
        std::vector<int> widgets;
        for (int const widget : backend().all(kind)) {
            if (!backend().prop(widget, "testId").starts_with("shell_")) {
                widgets.push_back(widget);
            }
        }
        return widgets;
    }

    /// @brief Whether the widget of @p kind with @p testId is a row of actions: the theme's action gap (8 px) apart.
    /// @param kind   The widget kind.
    /// @param testId The test id.
    /// @return Whether it is.
    [[nodiscard]] bool isActionRow(std::string_view kind, std::string_view testId) {
        return prop(kind, testId, "actionRow") == "true" && prop(kind, testId, "gap") == "2";
    }

    /// @brief Types @p text into the text input with @p testId and presses Enter, as a scanner does.
    /// @param testId The test id.
    /// @param text   The text.
    /// @throws std::runtime_error when no such input is mounted.
    void submit(std::string_view testId, std::string text) {
        auto const input = find("TextInput", testId);
        if (!input) {
            throw std::runtime_error{"StubScreen: no text input " + std::string{testId}};
        }
        backend().submit(*input, std::move(text));
    }

    /// @brief Fails the test, listing them, when the screen reported a problem.
    void requireNoProblems() const {
        for (std::string const& problem : problems()) {
            UNSCOPED_INFO(problem);
        }
        CHECK(problems().empty());
    }
};

}  // namespace lims::screens::stub::testing
