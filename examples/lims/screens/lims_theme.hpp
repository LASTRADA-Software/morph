// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <morph/ui/service.hpp>

/// @file
/// lims' look, drawn from the design mockups: the green accent, the tinted surfaces and the icons the screens use.

namespace lims::screens {

/// @brief Adds the theme to a bundle: its index, the base tokens, one token file per surface, and the icons.
/// @param served The bundle under construction.
/// @return Nothing, or the refusal of a file.
[[nodiscard]] std::expected<void, morph::ui::Refusal> addTheme(morph::ui::UiRegistry& served);

}  // namespace lims::screens
