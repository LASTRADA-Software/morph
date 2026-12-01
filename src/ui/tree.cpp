// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <morph/ui/tree.hpp>

namespace morph::ui {

namespace {

[[nodiscard]] TreeMove moveOf(std::vector<TreeRow> const& rows, std::size_t moved, std::size_t target,
                              DropPosition position) {
    return TreeMove{.key = rows.at(moved).key, .target = rows.at(target).key, .position = position};
}

}  // namespace

std::size_t treeSubtreeEnd(std::vector<TreeRow> const& rows, std::size_t index) {
    if (index >= rows.size()) {
        return rows.size();
    }
    std::size_t end = index + 1;
    while (end < rows.size() && rows.at(end).depth > rows.at(index).depth) {
        ++end;
    }
    return end;
}

std::optional<std::size_t> treeParentOf(std::vector<TreeRow> const& rows, std::size_t index) {
    for (std::size_t at = std::min(index, rows.size()); at > 0; --at) {
        if (rows.at(at - 1).depth < rows.at(index).depth) {
            return at - 1;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> treePreviousSibling(std::vector<TreeRow> const& rows, std::size_t index) {
    for (std::size_t at = index; at > 0; --at) {
        if (rows.at(at - 1).depth < rows.at(index).depth) {
            return std::nullopt;
        }
        if (rows.at(at - 1).depth == rows.at(index).depth) {
            return at - 1;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> treeNextSibling(std::vector<TreeRow> const& rows, std::size_t index) {
    std::size_t const next = treeSubtreeEnd(rows, index);
    if (next < rows.size() && rows.at(next).depth == rows.at(index).depth) {
        return next;
    }
    return std::nullopt;
}

std::optional<std::size_t> treeIndexOf(std::vector<TreeRow> const& rows, Key const& key) {
    auto const found = std::ranges::find_if(rows, [&key](TreeRow const& row) { return row.key == key; });
    if (found == rows.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(found - rows.begin());
}

std::optional<Key> treeFocusAfter(std::vector<TreeRow> const& before, std::vector<TreeRow> const& after,
                                  std::optional<Key> const& focused) {
    if (after.empty()) {
        return std::nullopt;
    }
    if (focused) {
        std::optional<std::size_t> place = treeIndexOf(before, *focused);
        while (place) {
            Key const& candidate = before.at(*place).key;
            if (treeIndexOf(after, candidate)) {
                return candidate;
            }
            place = treeParentOf(before, *place);
        }
    }
    return after.front().key;
}

bool treeMoveAllowed(std::vector<TreeRow> const& rows, Key const& moved, Key const& target) {
    auto const origin = treeIndexOf(rows, moved);
    auto const destination = treeIndexOf(rows, target);
    if (!origin || !destination) {
        return false;
    }
    return *destination < *origin || *destination >= treeSubtreeEnd(rows, *origin);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per key of the tree pattern.
TreeStep treeStep(std::vector<TreeRow> const& rows, std::size_t focused, TreeKey key, bool movable) {
    TreeStep step;
    if (focused >= rows.size()) {
        return step;
    }
    TreeRow const& row = rows.at(focused);
    switch (key) {
        case TreeKey::Up:
            if (focused > 0) {
                step.focus = focused - 1;
            }
            break;
        case TreeKey::Down:
            if (focused + 1 < rows.size()) {
                step.focus = focused + 1;
            }
            break;
        case TreeKey::Home:
            step.focus = 0;
            break;
        case TreeKey::End:
            step.focus = rows.size() - 1;
            break;
        case TreeKey::Right:
            if (row.hasChildren && !row.expanded) {
                step.toggles.push_back({.key = row.key, .open = true});
            } else if (row.hasChildren && focused + 1 < rows.size()) {
                step.focus = focused + 1;
            }
            break;
        case TreeKey::Left:
            if (row.hasChildren && row.expanded) {
                step.toggles.push_back({.key = row.key, .open = false});
            } else {
                step.focus = treeParentOf(rows, focused);
            }
            break;
        case TreeKey::OpenSiblings: {
            std::optional<std::size_t> const parent = treeParentOf(rows, focused);
            std::size_t const first = parent ? *parent + 1 : 0;
            std::size_t const end = parent ? treeSubtreeEnd(rows, *parent) : rows.size();
            for (std::size_t at = first; at < end; ++at) {
                if (rows.at(at).depth == row.depth && rows.at(at).hasChildren && !rows.at(at).expanded) {
                    step.toggles.push_back({.key = rows.at(at).key, .open = true});
                }
            }
            break;
        }
        case TreeKey::Enter:
            step.select = row.key;
            break;
        case TreeKey::MoveUp:
            if (auto const previous = treePreviousSibling(rows, focused); movable && previous) {
                step.move = moveOf(rows, focused, *previous, DropPosition::Before);
            }
            break;
        case TreeKey::MoveDown:
            if (auto const next = treeNextSibling(rows, focused); movable && next) {
                step.move = moveOf(rows, focused, *next, DropPosition::After);
            }
            break;
        case TreeKey::MoveIn:
            if (auto const previous = treePreviousSibling(rows, focused); movable && previous) {
                step.move = moveOf(rows, focused, *previous, DropPosition::Into);
            }
            break;
        case TreeKey::MoveOut:
            if (auto const parent = treeParentOf(rows, focused); movable && parent) {
                step.move = moveOf(rows, focused, *parent, DropPosition::After);
            }
            break;
        default:
            break;
    }
    return step;
}

}  // namespace morph::ui
