// SPDX-License-Identifier: Apache-2.0

#include "tui/layout.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <morph/ui/stretch_columns.hpp>
#include <numeric>
#include <ranges>
#include <stdexcept>
#include <string>

namespace morph::tui::layout {

namespace {

/// The item at `index`, checked: a span has no `at()` before C++26.
Item const& itemAt(std::span<Item const> items, std::size_t index) {
    if (index >= items.size()) {
        throw std::out_of_range{"morph::tui::layout: item " + std::to_string(index) + " past " +
                                std::to_string(items.size())};
    }
    return *std::next(items.begin(), static_cast<std::ptrdiff_t>(index));
}

// Sums and products of cell counts run in 64 bits: a weight, a gap or a Fixed amount may be anything an int holds,
// and the products and sums of several of them do not fit one.
using Wide = std::int64_t;

/// `value` clamped into the range of an int; an edge that far out is off any screen.
int saturate(Wide value) noexcept {
    return static_cast<int>(std::clamp<Wide>(value, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
}

bool isStretch(ui::Sizing const& sizing) noexcept { return sizing.kind == ui::Sizing::Kind::Stretch; }

Wide weightOf(ui::Sizing const& sizing) noexcept { return std::max(1, sizing.amount); }

int maximumOf(Bounds bounds) noexcept { return std::max(bounds.minimum, bounds.maximum); }

/// `extent` clamped into `bounds`.
int clampInto(int extent, Bounds bounds) noexcept {
    return std::clamp(extent, std::max(0, bounds.minimum), std::max(0, maximumOf(bounds)));
}

Bounds boundsOfItem(Item const& item) noexcept { return Bounds{.minimum = item.minimum, .maximum = item.maximum}; }

/// What an item that does not stretch asks for along a track of @p length cells: its amount while Fixed, that share
/// of the track rounded down while Percent, else its natural extent; clamped into its bounds.
int requestOf(Item const& item, int length) noexcept {
    int wanted = item.natural;
    if (item.sizing.kind == ui::Sizing::Kind::Fixed) {
        wanted = item.sizing.amount;
    } else if (item.sizing.kind == ui::Sizing::Kind::Percent) {
        wanted = static_cast<int>(Wide{std::max(0, length)} * std::clamp(item.sizing.amount, 0, 100) / 100);
    }
    return clampInto(std::max(0, wanted), boundsOfItem(item));
}

Wide gapsBetween(std::size_t count, int gap) noexcept {
    return count == 0 ? 0 : Wide{gap} * (static_cast<Wide>(count) - 1);
}

/// Shares `spare` by weight among the items `sharing` marks.
void shareSpare(std::span<Item const> items, std::vector<bool> const& sharing, std::vector<int>& sizes, Wide spare,
                Wide weights) {
    Wide given = 0;
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (sharing.at(index)) {
            // At most `spare`, which is at most the track's length: it fits an int.
            sizes.at(index) = static_cast<int>(spare * weightOf(itemAt(items, index).sizing) / weights);
            given += sizes.at(index);
        }
    }
    // Each share is rounded down by less than one cell, so fewer cells are left over than there are sharing items:
    // one pass hands them out.
    Wide remainder = spare - given;
    for (std::size_t index = 0; index < items.size() && remainder > 0; ++index) {
        if (sharing.at(index)) {
            ++sizes.at(index);
            --remainder;
        }
    }
}

/// Shares `spare` among the Stretch items by weight, each held within its bounds; what a held item leaves, or takes,
/// is shared again among the others. Each pass shares the room among the open items and clamps each share into its
/// bounds; if the clamping added length in total the items raised to their minimum are held there, if it removed
/// length the items cut to their maximum are, and if it changed nothing every item is. A pass holds at least one
/// item, so there are at most as many passes as Stretch items.
void shareBounded(std::span<Item const> items, std::vector<int>& sizes, Wide spare) {
    std::vector<bool> open(items.size());
    for (std::size_t index = 0; index < items.size(); ++index) {
        open.at(index) = isStretch(itemAt(items, index).sizing);
    }
    for (;;) {
        Wide weights = 0;
        for (std::size_t index = 0; index < items.size(); ++index) {
            weights += open.at(index) ? weightOf(itemAt(items, index).sizing) : 0;
        }
        if (weights == 0) {
            return;
        }
        shareSpare(items, open, sizes, std::max<Wide>(spare, 0), weights);
        std::vector<int> clamped(items.size());
        Wide added = 0;
        for (std::size_t index = 0; index < items.size(); ++index) {
            if (open.at(index)) {
                clamped.at(index) = clampInto(sizes.at(index), boundsOfItem(itemAt(items, index)));
                added += Wide{clamped.at(index)} - sizes.at(index);
            }
        }
        for (std::size_t index = 0; index < items.size(); ++index) {
            bool const violates =
                added > 0 ? clamped.at(index) > sizes.at(index) : clamped.at(index) < sizes.at(index);
            if (open.at(index) && (added == 0 || violates)) {
                sizes.at(index) = clamped.at(index);
                open.at(index) = false;
                spare -= sizes.at(index);
            }
        }
    }
}

/// Takes `deficit` cells off `sizes`, from the last one towards the first, none below its item's minimum.
void shrinkFromLast(std::span<Item const> items, std::vector<int>& sizes, Wide deficit) {
    for (std::size_t index = sizes.size(); index-- > 0 && deficit > 0;) {
        auto const take = std::min(Wide{sizes.at(index)} - std::max(0, itemAt(items, index).minimum), deficit);
        if (take > 0) {
            sizes.at(index) -= static_cast<int>(take);
            deficit -= take;
        }
    }
}

/// The leading edge of each of `extents` laid end to end with `gap` between them.
std::vector<int> edgesOf(std::span<int const> extents, int gap) {
    std::vector<int> edges;
    edges.reserve(extents.size());
    Wide position = 0;
    for (int const extent : extents) {
        edges.push_back(saturate(position));
        position += Wide{extent} + gap;
    }
    return edges;
}

int heightOf(GridCell const& cell) noexcept {
    return clampInto(
        std::max(0, cell.height.kind == ui::Sizing::Kind::Fixed ? cell.height.amount : cell.naturalHeight),
        cell.bounds);
}

}  // namespace

Bounds boundsOf(std::optional<int> minimum, std::optional<int> maximum) noexcept {
    return Bounds{.minimum = std::max(0, minimum.value_or(0)),
                  .maximum = maximum.value_or(std::numeric_limits<int>::max())};
}

std::vector<int> distribute(std::span<Item const> items, Track track) {
    std::vector<int> sizes;
    sizes.reserve(items.size());
    Wide used = 0;
    for (auto const& item : items) {
        sizes.push_back(isStretch(item.sizing) ? 0 : requestOf(item, track.length));
        used += sizes.back();
    }
    Wide const gaps = gapsBetween(items.size(), std::max(0, track.gap));
    shareBounded(items, sizes, Wide{track.length} - gaps - used);
    // Every item is within its bounds, so what overflows the track is the minimums: it is taken back from the last
    // items first, none below its minimum.
    Wide const total = std::accumulate(sizes.begin(), sizes.end(), Wide{0});
    if (Wide const deficit = total + gaps - Wide{track.length}; deficit > 0) {
        shrinkFromLast(items, sizes, deficit);
    }
    return sizes;
}

std::vector<int> planColumns(std::span<ColumnItem const> items, Track track) {
    std::vector<Item> asItems;
    asItems.reserve(items.size());
    std::vector<int> sizes;
    sizes.reserve(items.size());
    std::vector<ui::StretchColumn> stretching;
    Wide used = 0;
    for (auto const& column : items) {
        asItems.push_back(Item{.sizing = column.sizing, .natural = column.natural, .minimum = column.minimum});
        sizes.push_back(isStretch(column.sizing) ? 0 : requestOf(asItems.back(), track.length));
        used += sizes.back();
        if (isStretch(column.sizing)) {
            stretching.push_back(ui::StretchColumn{.natural = column.natural,
                                                   .least = column.least,
                                                   .floor = column.floor,
                                                   .weight = saturate(weightOf(column.sizing)),
                                                   .shrink = column.shrinks});
        }
    }
    Wide const gaps = gapsBetween(items.size(), std::max(0, track.gap));
    // Saturating is exact for the solver: the room is never above the track's length, and every negative room solves
    // as no room.
    std::vector<int> const stretched = ui::stretchWidths(stretching, saturate(Wide{track.length} - gaps - used));
    std::size_t next = 0;
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (isStretch(itemAt(asItems, index).sizing)) {
            sizes.at(index) = stretched.at(next++);
        }
    }

    Wide total = 0;
    for (std::size_t index = 0; index < items.size(); ++index) {
        sizes.at(index) = std::max({sizes.at(index), itemAt(asItems, index).minimum, 0});
        total += sizes.at(index);
    }
    if (Wide const overflow = total + gaps - Wide{track.length}; overflow > 0) {
        shrinkFromLast(asItems, sizes, overflow);
    }
    return sizes;
}

int crossExtent(ui::Sizing sizing, int space, Bounds bounds) {
    int const wanted = sizing.kind == ui::Sizing::Kind::Fixed ? sizing.amount : space;
    return std::clamp(clampInto(wanted, bounds), 0, std::max(0, space));
}

GridPlan planGrid(int columns, std::span<GridCell const> cells, Track width, int rowGap) {
    std::vector<Item> const equal(static_cast<std::size_t>(std::max(1, columns)),
                                  Item{.sizing = ui::Sizing::stretch(1), .natural = 0});
    return planGrid(equal, cells, width, rowGap);
}

GridPlan planGrid(std::span<Item const> columns, std::span<GridCell const> cells, Track width, int rowGap) {
    std::vector<Item> const single{Item{.sizing = ui::Sizing::stretch(1), .natural = 0}};
    std::span<Item const> const tracks = columns.empty() ? std::span<Item const>{single} : columns;
    // Bounded by memory, as the column widths are, so it saturates rather than overflows.
    int const count = saturate(static_cast<Wide>(tracks.size()));
    GridPlan plan;
    plan.columnGap = std::max(0, width.gap);
    plan.rowGap = std::max(0, rowGap);
    plan.columnWidths = distribute(tracks, Track{.length = width.length, .gap = plan.columnGap});
    plan.columnX = edgesOf(plan.columnWidths, plan.columnGap);

    int column = 0;
    int row = 0;
    for (auto const& cell : cells) {
        int const span = std::clamp(cell.span, 1, count);
        // Compared as a difference: `column + span` overflows for a column count near the int range.
        bool const wraps = span > count - column;
        if (wraps) {
            ++row;
            column = 0;
        }
        plan.slots.push_back(GridSlot{.column = column, .row = row, .span = span});
        if (plan.rowHeights.empty() || wraps) {
            plan.rowHeights.push_back(heightOf(cell));
        } else {
            plan.rowHeights.back() = std::max(plan.rowHeights.back(), heightOf(cell));
        }
        column += span;
    }
    plan.rowY = edgesOf(plan.rowHeights, plan.rowGap);
    return plan;
}

namespace {

/// An item's basis along a wrapping line of @p length cells: a stretch item's minimum, no more than its natural
/// extent when it has one (it needs no more room than it fills), else what it asks for.
int basisOf(Item const& item, int length) noexcept {
    if (isStretch(item.sizing) && item.minimum > 0) {
        int const wanted = item.natural > 0 ? std::min(item.minimum, item.natural) : item.minimum;
        return std::min({wanted, maximumOf(boundsOfItem(item)), std::max(0, length)});
    }
    return std::min(requestOf(item, length), std::max(0, length));
}

/// The value at `index`, checked.
int valueAt(std::span<int const> values, std::size_t index) {
    if (index >= values.size()) {
        throw std::out_of_range{"morph::tui::layout: value " + std::to_string(index) + " past " +
                                std::to_string(values.size())};
    }
    return *std::next(values.begin(), static_cast<std::ptrdiff_t>(index));
}

/// How a line's spare room is spread: before the first item, between each pair, and how many gaps get one more cell.
struct Spread {
    Wide lead = 0;
    Wide extra = 0;
    Wide remainder = 0;
};

/// The spread of @p spare cells over the items of @p extents under @p justify.
Spread spreadOf(ui::Justify justify, Wide spare, std::span<int const> extents) {
    Spread spread;
    if (justify == ui::Justify::Center) {
        spread.lead = spare / 2;
    } else if (justify == ui::Justify::End) {
        spread.lead = spare;
    } else if (justify == ui::Justify::Between && extents.size() > 1) {
        auto const gaps = static_cast<Wide>(extents.size()) - 1;
        spread.extra = spare / gaps;
        spread.remainder = spare % gaps;
    }
    return spread;
}

/// Places one line's @p members (indices into @p items, in order) in @p length cells.
void placeLine(std::span<Item const> items, std::span<std::size_t const> members, std::span<int const> bases,
               Track width, ui::Justify justify, int line, std::vector<WrapPlaced>& placed) {
    // Items with a basis share the line and its gaps; the others take no space and no gap.
    std::vector<Item> sharing;
    std::vector<std::size_t> sharers;
    for (std::size_t const member : members) {
        int const basis = valueAt(bases, member);
        if (basis > 0) {
            Item item = itemAt(items, member);
            if (isStretch(item.sizing)) {
                // The line was filled by the item's basis, which is capped at its natural extent. Raising its share to
                // the uncapped minimum would take the room from the items after it.
                item.minimum = std::min(item.minimum, basis);
            } else {
                item.sizing = ui::Sizing::fixed(basis);
                item.minimum = 0;
                item.maximum = std::numeric_limits<int>::max();
            }
            sharing.push_back(item);
            sharers.push_back(member);
        }
    }
    std::vector<int> const extents = distribute(sharing, width);
    Wide const used =
        std::accumulate(extents.begin(), extents.end(), Wide{0}) + gapsBetween(extents.size(), width.gap);
    Wide const spare = std::max<Wide>(0, Wide{width.length} - used);
    bool const stretches = std::ranges::any_of(sharing, [](Item const& item) { return isStretch(item.sizing); });
    auto const [lead, extra, startRemainder] = !stretches && spare > 0 ? spreadOf(justify, spare, extents) : Spread{};
    Wide remainder = startRemainder;
    Wide cursor = lead;
    std::size_t next = 0;
    bool first = true;
    for (std::size_t const member : members) {
        if (next < sharers.size() && sharers.at(next) == member) {
            if (!first) {
                cursor += Wide{std::max(0, width.gap)} + extra + (remainder > 0 ? 1 : 0);
                remainder = std::max<Wide>(0, remainder - 1);
            }
            placed.at(member) = WrapPlaced{.line = line, .x = saturate(cursor), .width = extents.at(next)};
            cursor += extents.at(next);
            ++next;
            first = false;
        } else {
            placed.at(member) = WrapPlaced{.line = line, .x = saturate(cursor), .width = 0};
        }
    }
}

}  // namespace

WrapPlan planWrap(std::span<Item const> items, Track width, ui::Justify justify) {
    WrapPlan plan;
    plan.placed.resize(items.size());
    std::vector<int> bases;
    bases.reserve(items.size());
    for (Item const& item : items) {
        bases.push_back(basisOf(item, width.length));
    }
    int const gap = std::max(0, width.gap);
    std::vector<std::size_t> members;
    Wide used = 0;
    bool occupied = false;
    auto const flush = [&] {
        if (!members.empty()) {
            placeLine(items, members, bases, Track{.length = width.length, .gap = gap}, justify, plan.lines,
                      plan.placed);
            ++plan.lines;
            members.clear();
        }
        used = 0;
        occupied = false;
    };
    for (std::size_t index = 0; index < items.size(); ++index) {
        int const basis = bases.at(index);
        if (basis > 0 && occupied && used + gap + basis > width.length) {
            flush();
        }
        if (basis > 0) {
            used += (occupied ? gap : 0) + basis;
            occupied = true;
        }
        members.push_back(index);
    }
    flush();
    return plan;
}

::core::tui::Rect slotArea(GridPlan const& plan, GridSlot const& slot) {
    auto const first = static_cast<std::size_t>(slot.column);
    auto const spanned =
        plan.columnWidths | std::views::drop(first) | std::views::take(static_cast<std::size_t>(slot.span));
    Wide const width =
        std::accumulate(spanned.begin(), spanned.end(), Wide{0}) + (Wide{plan.columnGap} * std::max(0, slot.span - 1));
    auto const row = static_cast<std::size_t>(slot.row);
    return ::core::tui::Rect{.x = plan.columnX.at(first),
                             .y = plan.rowY.at(row),
                             .width = saturate(width),
                             .height = plan.rowHeights.at(row)};
}

::core::tui::Rect pad(::core::tui::Rect area, int vertical, int horizontal) {
    Wide const rows = std::max(0, vertical);
    Wide const columns = std::max(0, horizontal);
    return ::core::tui::Rect{.x = saturate(area.x + columns),
                             .y = saturate(area.y + rows),
                             .width = saturate(std::max<Wide>(0, area.width - (2 * columns))),
                             .height = saturate(std::max<Wide>(0, area.height - (2 * rows)))};
}

int stepCells(int step, ui::Axis axis) noexcept {
    static constexpr std::array<int, ui::kMaxSpacingStep + 1> kRows{0, 0, 0, 1, 1, 2};
    static constexpr std::array<int, ui::kMaxSpacingStep + 1> kColumns{0, 1, 1, 2, 2, 3};
    auto const index = static_cast<std::size_t>(ui::spacingStep(step));
    return axis == ui::Axis::Vertical ? kRows.at(index) : kColumns.at(index);
}

}  // namespace morph::tui::layout
