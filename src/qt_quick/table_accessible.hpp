// SPDX-License-Identifier: Apache-2.0

#pragma once

class QQuickItem;

namespace morph::qt_quick::detail {

/// Installs, once per process, the accessibility factory that presents every `MorphTable` as a table of cells: a
/// `Table` node with `QAccessibleTableInterface`, whose `cellAt` gives `Cell` nodes with
/// `QAccessibleTableCellInterface` (place, extent, selection, column header). QML's `Accessible` has no table or cell
/// interface, so this is the one way a screen reader's table navigation reaches a table's cells.
///
/// It must run before the first table's interface is asked for: Qt caches an object's interface, and one made by Qt
/// Quick's own factory first stays. The backend's context installs it as it is made, before any QML item exists.
void installTableAccessibility();

/// Tells assistive technology which cell of @p table the keys are on, while the table has the keyboard focus: the
/// table holds the focus for its cells, so a move among them is no focus change of an item.
void reportFocusCell(QQuickItem& table);

}  // namespace morph::qt_quick::detail
