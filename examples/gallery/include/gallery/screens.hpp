// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/ui/author.hpp>

/// @file
/// The gallery's screens as the C++ builders write it. Apart from `gallery.hpp`, so a translation unit that needs only
/// the served bundle does not compile the builders.

namespace gallery {

/// @brief The screen with every node kind.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen homeScreen();

/// @brief The screen whose form has every field kind.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen fieldsScreen();

}  // namespace gallery
