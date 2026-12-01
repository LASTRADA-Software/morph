// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <morph/ui/view.hpp>
#include <optional>
#include <vector>

namespace morph::ui {

/// @brief A key a tree answers; each frontend maps its own key events onto these.
enum class TreeKey : std::uint8_t {
    Up,            ///< The row above.
    Down,          ///< The row below.
    Left,          ///< Closes the row, or goes to its parent.
    Right,         ///< Opens the row, or goes to its first child.
    Home,          ///< The first row.
    End,           ///< The last row.
    OpenSiblings,  ///< `*`: opens every closed row beside the focused one that has children.
    Enter,         ///< Selects the focused row.
    MoveUp,        ///< Ctrl+Up: before the previous sibling.
    MoveDown,      ///< Ctrl+Down: after the next sibling.
    MoveIn,        ///< Ctrl+Right: into the previous sibling, as its last child.
    MoveOut,       ///< Ctrl+Left: after the parent.
};

/// @brief A row a key opens or closes.
struct TreeToggle {
    /// @brief The row's key.
    Key key;
    /// @brief Whether the row is to be open.
    bool open = false;
};

/// @brief A move of one row relative to another.
struct TreeMove {
    /// @brief The row moved.
    Key key;
    /// @brief The row it goes beside or into.
    Key target;
    /// @brief Where, relative to @ref target.
    DropPosition position = DropPosition::Into;
};

/// @brief What one key does to a tree.
struct TreeStep {
    /// @brief The row focus goes to, as an index into the rows; disengaged leaves it.
    std::optional<std::size_t> focus;
    /// @brief The rows to open or close, in row order.
    std::vector<TreeToggle> toggles;
    /// @brief The row to select; disengaged selects none.
    std::optional<Key> select;
    /// @brief The row to move; disengaged moves none.
    std::optional<TreeMove> move;
};

/// @brief The index one past the last row of a row's subtree: the rows after it that are deeper than it.
/// @param rows The visible rows, depth first.
/// @param index A row.
/// @return `index + 1` for a row with no visible children, and the row count at most.
[[nodiscard]] MORPH_API std::size_t treeSubtreeEnd(std::vector<TreeRow> const& rows, std::size_t index);

/// @brief The row a row hangs from.
/// @param rows The visible rows, depth first.
/// @param index A row.
/// @return The nearest row above it that is shallower; disengaged for a top-level row.
[[nodiscard]] MORPH_API std::optional<std::size_t> treeParentOf(std::vector<TreeRow> const& rows, std::size_t index);

/// @brief The row before a row under the same parent.
/// @param rows The visible rows, depth first.
/// @param index A row.
/// @return Its index; disengaged for a first child.
[[nodiscard]] MORPH_API std::optional<std::size_t> treePreviousSibling(std::vector<TreeRow> const& rows,
                                                                       std::size_t index);

/// @brief The row after a row under the same parent.
/// @param rows The visible rows, depth first.
/// @param index A row.
/// @return Its index; disengaged for a last child.
[[nodiscard]] MORPH_API std::optional<std::size_t> treeNextSibling(std::vector<TreeRow> const& rows,
                                                                   std::size_t index);

/// @brief What a key does when the row at @p focused has the focus.
/// @param rows The visible rows, depth first.
/// @param focused The focused row; past the end does nothing.
/// @param key The key.
/// @param movable Whether the tree moves rows; the move keys do nothing when it does not.
/// @return What to do.
[[nodiscard]] MORPH_API TreeStep treeStep(std::vector<TreeRow> const& rows, std::size_t focused, TreeKey key,
                                          bool movable);

/// @brief Whether a row may be moved beside or into another: both are shown, and the target is not the row or inside
///        its subtree.
/// @param rows The visible rows, depth first.
/// @param moved The key of the row moved.
/// @param target The key of the row it goes beside or into.
/// @return True when the move may be reported.
[[nodiscard]] MORPH_API bool treeMoveAllowed(std::vector<TreeRow> const& rows, Key const& moved, Key const& target);

/// @brief The row the focus goes to when the rows change.
/// @param before The rows as they were.
/// @param after The rows as they are.
/// @param focused The key of the row that had the focus; disengaged when none had.
/// @return The same row if it is still shown; else its nearest ancestor that is, as @p before has them; else the first
///         row; disengaged when there are no rows.
[[nodiscard]] MORPH_API std::optional<Key> treeFocusAfter(std::vector<TreeRow> const& before,
                                                          std::vector<TreeRow> const& after,
                                                          std::optional<Key> const& focused);

/// @brief The index of a row.
/// @param rows The visible rows.
/// @param key A row's key.
/// @return Its index; disengaged when no shown row has it.
[[nodiscard]] MORPH_API std::optional<std::size_t> treeIndexOf(std::vector<TreeRow> const& rows, Key const& key);

}  // namespace morph::ui
