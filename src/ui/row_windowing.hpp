// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <morph/ui/mount.hpp>

namespace morph::ui::detail {

// Whether a table over a document's rows realizes every row: exactly while `windowingOf` windows none of its rows.
// The mount draws a row's spans only then, and a grid's source covers the cells under a span only then, so both ask
// here and a cell is covered exactly while the mount hides it.
[[nodiscard]] inline bool realizesEveryRow(Virtualization const& virtualization, std::size_t rows,
                                           std::size_t visibleColumns) {
    return !windowingOf(virtualization, rows, visibleColumns, /*serverMode*/ false).rows;
}

}  // namespace morph::ui::detail
