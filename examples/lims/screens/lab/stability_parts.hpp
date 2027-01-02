// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/ui/author.hpp>
#include <string>

#include "kit/kit.hpp"
#include "lims/lab/dto/stability_dto.hpp"

/// @file
/// What the two stability screens word the same way: a storage condition's climate.

namespace lims::screens::lab {

namespace ui = morph::ui::author;

/// @brief The climate of a storage condition, its temperature and relative humidity.
/// @param condition The condition's name, as `StabilityPullView::condition` carries it.
/// @return The text.
[[nodiscard]] inline ui::Handle<std::string> climate(ui::AnyHandle const& condition) {
    // The units are joined with no-break spaces, so a climate never breaks between a number and its unit.
    return ui::cond(ui::eq(condition, "LongTerm"),
                    ui::t("lims.lab.stability.longTerm", "25\u00a0°C / 60\u00a0%\u00a0RH"),
                    ui::cond(ui::eq(condition, "Intermediate"),
                             ui::t("lims.lab.stability.intermediate", "30\u00a0°C / 65\u00a0%\u00a0RH"),
                             ui::cond(ui::eq(condition, "Accelerated"),
                                      ui::t("lims.lab.stability.accelerated", "40\u00a0°C / 75\u00a0%\u00a0RH"),
                                      ui::t("lims.lab.stability.refrigerated", "5\u00a0°C"))));
}

/// @brief A storage condition in full: its climate, then its name.
/// @param condition The condition's name.
/// @return The text.
[[nodiscard]] inline ui::Handle<std::string> conditionText(ui::AnyHandle const& condition) {
    return ui::format("{0} · {1}", {climate(condition), kit::statusWord<StorageCondition>(condition)});
}

}  // namespace lims::screens::lab
