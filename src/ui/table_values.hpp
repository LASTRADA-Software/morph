// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>

namespace morph::ui::detail {

/// The element values of a table: the names a document may read below a table's id. The loader refuses any other
/// name, and the interpreter writes every table value it answers through `tableValue`, so a value the interpreter
/// answers is always one a document can read. A test compares this list with the names written through
/// `tableValue` in src/ui, so a name listed here and never answered fails it rather than reading null on every table.
inline constexpr std::array<std::string_view, 27> kTableValues = {
    "selection",      "activeKey",   "sort",         "filters",           "viewCount",     "viewCountKind",
    "undecided",      "awaiting",    "failed",       "sourceCount",       "selectedCount", "pending",
    "error",          "page",        "pageCount",    "pageFirst",         "pageLast",      "layout",
    "visibleColumns", "hiddenCount", "selectionSet", "selectedCountKind", "busyCount",     "modifiedCount",
    "modifiedRows",   "errorCount",  "editing"};

/// A table value's name, checked where it is written: a name not in `kTableValues` is not a constant expression, so
/// the interpreter cannot answer a value the loader would refuse.
/// @param name The value's name.
/// @return @p name.
[[nodiscard]] consteval std::string_view tableValue(std::string_view name) {
    if (std::ranges::find(kTableValues, name) == kTableValues.end()) {
        throw std::logic_error{"not a table element value; add it to kTableValues"};
    }
    return name;
}

}  // namespace morph::ui::detail
