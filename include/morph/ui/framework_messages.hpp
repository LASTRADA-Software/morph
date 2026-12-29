// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "expression.hpp"
#include "morph/export.hpp"

/// @file
/// @brief The messages the framework words itself, and the lookup that puts an application's words before them.
///
/// Specified in `docs/spec/ui/catalogue.md`, "The framework's messages".

namespace morph::ui {

/// @brief The framework's message for a key: the texts of `morph.jobs.*`, in English and German.
/// @param key    The key.
/// @param locale The locale, a BCP 47 tag; German for `de` and its regions, English for any other.
/// @return The pattern, in the ui/1 message subset; empty for a key the framework has no message for.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a message key, then a locale tag.
[[nodiscard]] MORPH_API std::optional<std::string_view> frameworkMessage(std::string_view key,
                                                                         std::string_view locale);

/// @brief The pattern for a key: the application's, else the framework's.
/// @param key    The key.
/// @param format The session's locale and translations.
/// @return The pattern; empty when neither has one.
/// @throws Whatever the application's translations throw.
[[nodiscard]] MORPH_API std::optional<std::string> messagePattern(std::string_view key, FormatContext const& format);

}  // namespace morph::ui
