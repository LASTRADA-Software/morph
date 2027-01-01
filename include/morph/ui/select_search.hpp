// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>

namespace morph::ui {

/// @brief Who filters the options of a `Select` by what the user types into its open list.
enum class SelectSearch : std::uint8_t {
    None,    ///< The list has no search line.
    Client,  ///< The list shows the options whose label or detail contains the text.
    Server,  ///< The text is reported, and the list shows the options it is then given.
};

}  // namespace morph::ui
