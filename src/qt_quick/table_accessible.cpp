// SPDX-License-Identifier: Apache-2.0
//
// A MorphTable as assistive technology reads a table. QML's `Accessible` gives an item a role, a name and a state,
// but no table or cell interface, so the table's node is made here instead: the same node Qt Quick would make (its
// name, its children, its focus), with `QAccessibleTableInterface` on it. Its cells are nodes of their own, made on
// demand by `cellAt`, each with `QAccessibleTableCellInterface`; they read the cell's item, never replace it, so the
// controls inside a cell keep the nodes, actions and values Qt Quick gives them.

#include "qt_quick/table_accessible.hpp"

#include <QAccessible>
#include <QAccessibleInterface>
#include <QAccessibleObject>
#include <QAccessibleTableCellInterface>
#include <QAccessibleTableInterface>
#include <QAccessibleTableModelChangeEvent>
#include <QJSValue>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QWindow>
#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace morph::qt_quick::detail {
namespace {

/// The property only `MorphTable` declares, by which the factory knows a table's item.
constexpr char const* kTableMarker = "accessibleTable";

/// How deep `textOf` looks for a name under a cell whose own node has none: a cell is a value, a value with a unit
/// or a small group, never a deep tree.
constexpr int kTextDepth = 8;

/// The item's `Accessible` attached object, or null while QML has made none. The attached object is a QObject child
/// of its item.
QObject* attachedOf(QQuickItem const& item) {
    for (QObject* const child : item.children()) {
        if (child->inherits("QQuickAccessibleAttached")) {
            return child;
        }
    }
    return nullptr;
}

/// Whether Qt Quick presents @p item as a node of its own: it has `Accessible` properties and is not ignored.
bool isNode(QQuickItem const& item) {
    QObject const* const attached = attachedOf(item);
    return attached != nullptr && !attached->property("ignored").toBool();
}

/// The items under @p item that are nodes, nearest first: an item that is not one is looked through, as Qt Quick's
/// own node does with its children.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
void nodesUnder(QQuickItem const& item, QList<QQuickItem*>& out) {
    for (QQuickItem* const child : item.childItems()) {
        if (isNode(*child)) {
            out.append(child);
        } else {
            nodesUnder(*child, out);
        }
    }
}

/// @p item's bounds on the screen.
QRect screenRectOf(QQuickItem const& item) {
    QQuickWindow const* const window = item.window();
    if (window == nullptr) {
        return {};
    }
    QRectF const scene = item.mapRectToScene(QRectF{0, 0, item.width(), item.height()});
    return QRect{window->mapToGlobal(scene.topLeft().toPoint()), scene.size().toSize()};
}

/// A QML `var` property as a list: QML hands an array over as a QJSValue.
QVariantList listOf(QVariant value) {
    if (value.canConvert<QJSValue>() && value.metaType() == QMetaType::fromType<QJSValue>()) {
        value = value.value<QJSValue>().toVariant();
    }
    return value.toList();
}

/// What a node reads as: its name, or while it has none, its children's, in order.
// NOLINTNEXTLINE(misc-no-recursion): an accessibility tree, walked down a bounded depth.
QString textOf(QAccessibleInterface* node, int depth) {
    if (node == nullptr || !node->isValid()) {
        return {};
    }
    QString name = node->text(QAccessible::Name);
    if (!name.isEmpty() || depth >= kTextDepth) {
        return name;
    }
    QStringList parts;
    for (int index = 0; index < node->childCount(); ++index) {
        QString part = textOf(node->child(index), depth + 1);
        if (!part.isEmpty()) {
            parts.append(std::move(part));
        }
    }
    return parts.join(QLatin1Char{' '});
}

/// What a cell's item reads as: its own node's text, or that of the nodes under it.
QString cellText(QQuickItem& cell) {
    if (isNode(cell)) {
        return textOf(QAccessible::queryAccessibleInterface(&cell), 0);
    }
    QList<QQuickItem*> nodes;
    nodesUnder(cell, nodes);
    QStringList parts;
    for (QQuickItem* const node : std::as_const(nodes)) {
        QString part = textOf(QAccessible::queryAccessibleInterface(node), 0);
        if (!part.isEmpty()) {
            parts.append(std::move(part));
        }
    }
    return parts.join(QLatin1Char{' '});
}

/// How @p row draws its cell in @p column: 0 loaded, 1 not loaded, 2 failed to load (the row's `cellLoads`, which C++
/// writes by column as text).
int loadOf(QQuickItem const& row, int column) {
    QVariant loads = row.property("cellLoads");
    if (loads.metaType() == QMetaType::fromType<QJSValue>()) {
        loads = loads.value<QJSValue>().toVariant();
    }
    return loads.toMap().value(QString::number(column)).toInt();
}

/// What a cell that has not loaded reads as, by its load: a cell's content stays bound while it is hidden, and a
/// typed row holds a default there, so reading it would announce a value that has not arrived.
QString loadText(int load) { return load == 2 ? QStringLiteral("Could not be loaded") : QStringLiteral("Loading"); }

/// The table's data rows as a screen reader counts them: every shown row of the table, a heading and a summary row
/// included. Over a source they are numbered by view row, so a row not realized has a number and no item; otherwise
/// by their order.
class Rows {
public:
    explicit Rows(QQuickItem const& table)
        : _source{table.property("sourceRows").toBool()},
          _total{std::max(table.property("totalRows").toInt(), table.property("accessibleRowCount").toInt())} {
        auto const* const holder = table.property("rowsHolder").value<QQuickItem*>();
        if (holder == nullptr) {
            return;
        }
        for (QQuickItem* const row : holder->childItems()) {
            if (row->isVisible() && row->property("table").value<QQuickItem*>() == &table) {
                _rows.append(row);
            }
        }
    }

    /// How many rows the table has.
    [[nodiscard]] int count() const {
        if (!_source) {
            return static_cast<int>(_rows.size());
        }
        int count = std::max(0, _total);
        for (QQuickItem const* const row : _rows) {
            count = std::max(count, row->property("viewRow").toInt() + 1);
        }
        return count;
    }

    /// The row numbered @p index, or null while it is not realized.
    [[nodiscard]] QQuickItem* at(int index) const {
        if (index < 0) {
            return nullptr;
        }
        if (!_source) {
            return index < _rows.size() ? _rows.at(index) : nullptr;
        }
        auto const found = std::ranges::find_if(
            _rows, [index](QQuickItem const* row) { return row->property("viewRow").toInt() == index; });
        return found != _rows.end() ? *found : nullptr;
    }

    /// @p row's number.
    [[nodiscard]] int indexOf(QQuickItem const& row) const {
        return _source ? row.property("viewRow").toInt() : static_cast<int>(_rows.indexOf(&row));
    }

    /// The realized rows.
    [[nodiscard]] QList<QQuickItem*> const& realized() const noexcept { return _rows; }

private:
    bool _source;
    int _total;
    QList<QQuickItem*> _rows;
};

/// The cell of @p row in @p column, or null: the cell the row places in that column (`measuredIndex`), or a heading
/// row's one cell for the first column.
QQuickItem* cellOf(QQuickItem const& row, int column) {
    auto const* const cells = row.property("content").value<QQuickItem*>();
    if (cells == nullptr) {
        return nullptr;
    }
    QList<QQuickItem*> const children = cells->childItems();
    if (row.property("heading").toBool()) {
        return column == 0 && !children.isEmpty() ? children.front() : nullptr;
    }
    for (QQuickItem* const cell : children) {
        QVariant const placed = cell->property("measuredIndex");
        if (placed.isValid() && placed.toInt() == column) {
            return cell;
        }
    }
    return nullptr;
}

/// The place of the cell that is shown at row @p index and @p column of @p rows: the place itself, or that of the cell
/// whose span covers it.
std::pair<int, int> shownAt(Rows const& rows, int index, int column) {
    for (int above = index; above >= 0; --above) {
        QQuickItem const* const row = rows.at(above);
        if (row == nullptr) {
            break;
        }
        for (QVariant const& entry : listOf(row->property("spanPlan"))) {
            QVariantMap const span = entry.toMap();
            if (above + span.value(QStringLiteral("rows"), 1).toInt() > index &&
                std::ranges::any_of(listOf(span.value(QStringLiteral("over"))),
                                    [column](QVariant const& over) { return over.toInt() == column; })) {
                return {above, span.value(QStringLiteral("column")).toInt()};
            }
        }
        if (listOf(row->property("coveredColumns")).isEmpty()) {
            break;
        }
    }
    return {index, column};
}

/// How many rows and columns the cell of @p row in @p column covers: its span, if it has one.
std::pair<int, int> extentOf(QQuickItem const& row, int column) {
    for (QVariant const& entry : listOf(row.property("spanPlan"))) {
        QVariantMap const span = entry.toMap();
        if (span.value(QStringLiteral("column")).toInt() == column) {
            return {std::max(1, span.value(QStringLiteral("rows"), 1).toInt()),
                    std::max(1, static_cast<int>(listOf(span.value(QStringLiteral("over"))).size()))};
        }
    }
    return {1, 1};
}

/// The header item of @p column in @p table, or null while it is not drawn.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
QQuickItem* headerIn(QQuickItem const& item, QString const& name) {
    for (QQuickItem* const child : item.childItems()) {
        if (child->objectName() == name) {
            return child;
        }
        if (QQuickItem* const found = headerIn(*child, name)) {
            return found;
        }
    }
    return nullptr;
}

QQuickItem* headerOf(QQuickItem const& table, int column) {
    return headerIn(table, QStringLiteral("header%1").arg(column));
}

/// One cell of a table, as assistive technology reads it. It has no object of its own: it reads its cell's item and
/// its row's, and stops being valid once either goes.
// NOLINTNEXTLINE(misc-multiple-inheritance): Qt finds a node's table cell interface by casting the node to it.
class CellAccessible final : public QAccessibleInterface, public QAccessibleTableCellInterface {
public:
    /// Where a cell node reads from: the table, the row and cell items, and the cell's place.
    struct Place {
        QQuickItem* table = nullptr;
        QQuickItem* row = nullptr;
        QQuickItem* cell = nullptr;
        int rowIndex = 0;
        int column = 0;
    };

    explicit CellAccessible(Place const& place)
        : _table{place.table}, _row{place.row}, _cell{place.cell}, _rowIndex{place.rowIndex}, _column{place.column} {}

    [[nodiscard]] bool holds(QQuickItem const* row, QQuickItem const* cell) const {
        return _row.data() == row && _cell.data() == cell;
    }

    [[nodiscard]] bool isValid() const override { return _table != nullptr && _row != nullptr && _cell != nullptr; }
    [[nodiscard]] QObject* object() const override { return nullptr; }
    [[nodiscard]] QWindow* window() const override { return _table != nullptr ? _table->window() : nullptr; }

    [[nodiscard]] QAccessibleInterface* parent() const override {
        return _table != nullptr ? QAccessible::queryAccessibleInterface(_table.data()) : nullptr;
    }
    [[nodiscard]] QAccessibleInterface* child(int /*index*/) const override { return nullptr; }
    [[nodiscard]] int childCount() const override { return 0; }
    [[nodiscard]] int indexOfChild(QAccessibleInterface const* /*child*/) const override { return -1; }
    [[nodiscard]] QAccessibleInterface* childAt(int /*x*/, int /*y*/) const override { return nullptr; }

    [[nodiscard]] QString text(QAccessible::Text type) const override {
        if (!isValid() || (type != QAccessible::Name && type != QAccessible::Value)) {
            return {};
        }
        if (int const load = loadOf(*_row, _column); load != 0) {
            return type == QAccessible::Name ? loadText(load) : QString{};
        }
        return cellText(*_cell);
    }
    void setText(QAccessible::Text /*type*/, QString const& /*text*/) override {}
    [[nodiscard]] QRect rect() const override { return isValid() ? screenRectOf(*_cell) : QRect{}; }
    [[nodiscard]] QAccessible::Role role() const override { return QAccessible::Cell; }

    [[nodiscard]] QAccessible::State state() const override {
        QAccessible::State state;
        if (!isValid()) {
            state.invalid = true;
            return state;
        }
        state.selectable = true;
        state.selected = isSelected();
        // Over a source the table holds the focus for its cells.
        state.focusable = _table->property("sourceRows").toBool();
        state.focused = state.focusable && _table->hasActiveFocus() &&
                        _table->property("focusedColumnIndex").toInt() == _column &&
                        _table->property("focusedRowIndex").toInt() == _rowIndex;
        state.invisible = !_cell->isVisible();
        return state;
    }

    void* interface_cast(QAccessible::InterfaceType type) override {
        return type == QAccessible::TableCellInterface ? static_cast<QAccessibleTableCellInterface*>(this) : nullptr;
    }

    [[nodiscard]] bool isSelected() const override { return _row != nullptr && _row->property("selected").toBool(); }

    [[nodiscard]] QList<QAccessibleInterface*> columnHeaderCells() const override {
        QQuickItem* const header = _table != nullptr ? headerOf(*_table, _column) : nullptr;
        QAccessibleInterface* const node = header != nullptr ? QAccessible::queryAccessibleInterface(header) : nullptr;
        return node != nullptr ? QList<QAccessibleInterface*>{node} : QList<QAccessibleInterface*>{};
    }
    [[nodiscard]] QList<QAccessibleInterface*> rowHeaderCells() const override { return {}; }
    [[nodiscard]] int columnIndex() const override { return _column; }
    [[nodiscard]] int rowIndex() const override { return _rowIndex; }
    [[nodiscard]] int columnExtent() const override { return _row != nullptr ? extentOf(*_row, _column).second : 1; }
    [[nodiscard]] int rowExtent() const override { return _row != nullptr ? extentOf(*_row, _column).first : 1; }
    [[nodiscard]] QAccessibleInterface* table() const override { return parent(); }

private:
    QPointer<QQuickItem> _table;
    QPointer<QQuickItem> _row;
    QPointer<QQuickItem> _cell;
    int _rowIndex;
    int _column;
};

/// A MorphTable's node: the node Qt Quick would make for it, in role `Table`, with the table interface.
// NOLINTNEXTLINE(misc-multiple-inheritance): Qt finds a node's table interface by casting the node to it.
class TableAccessible final : public QAccessibleObject, public QAccessibleTableInterface {
public:
    explicit TableAccessible(QQuickItem& table) : QAccessibleObject{&table} {}

    TableAccessible(TableAccessible const&) = delete;
    TableAccessible& operator=(TableAccessible const&) = delete;
    TableAccessible(TableAccessible&&) = delete;
    TableAccessible& operator=(TableAccessible&&) = delete;

    // The cells are registered with Qt's cache as they are made; they go with the table.
    ~TableAccessible() override { dropCells(); }

    [[nodiscard]] QQuickItem* item() const { return qobject_cast<QQuickItem*>(object()); }

    [[nodiscard]] QWindow* window() const override { return item() != nullptr ? item()->window() : nullptr; }

    // The nearest ancestor that is a node, or the window once the content item is reached, as Qt Quick's own node.
    [[nodiscard]] QAccessibleInterface* parent() const override {
        QQuickItem const* const self = item();
        if (self == nullptr) {
            return nullptr;
        }
        QQuickWindow* const window = self->window();
        QQuickItem const* const content = window != nullptr ? window->contentItem() : nullptr;
        for (QQuickItem* up = self->parentItem(); up != nullptr; up = up->parentItem()) {
            if (up == content) {
                return QAccessible::queryAccessibleInterface(window);
            }
            if (isNode(*up)) {
                return QAccessible::queryAccessibleInterface(up);
            }
        }
        return nullptr;
    }

    [[nodiscard]] QAccessibleInterface* child(int index) const override {
        QList<QQuickItem*> const nodes = children();
        return index >= 0 && index < nodes.size() ? QAccessible::queryAccessibleInterface(nodes.at(index)) : nullptr;
    }
    [[nodiscard]] int childCount() const override { return static_cast<int>(children().size()); }
    // The cell the keys are on, while the table holds the focus for it.
    [[nodiscard]] QAccessibleInterface* focusChild() const override {
        QQuickItem const* const table = item();
        if (table == nullptr || !table->hasActiveFocus() || !table->property("sourceRows").toBool()) {
            return QAccessibleObject::focusChild();
        }
        return cellAt(table->property("focusedRowIndex").toInt(), table->property("focusedColumnIndex").toInt());
    }
    [[nodiscard]] int indexOfChild(QAccessibleInterface const* node) const override {
        auto* const childItem = node != nullptr ? qobject_cast<QQuickItem*>(node->object()) : nullptr;
        return childItem != nullptr ? static_cast<int>(children().indexOf(childItem)) : -1;
    }
    [[nodiscard]] QAccessibleInterface* childAt(int x, int y) const override {
        for (int index = childCount() - 1; index >= 0; --index) {
            QAccessibleInterface* const node = child(index);
            if (node != nullptr && node->rect().contains(x, y)) {
                return node;
            }
        }
        return nullptr;
    }

    [[nodiscard]] QString text(QAccessible::Text type) const override {
        QObject const* const attached = item() != nullptr ? attachedOf(*item()) : nullptr;
        if (attached == nullptr) {
            return {};
        }
        // Not a switch: `QAccessible::Identifier` and `Accessible.id` are Qt 6.8's, and the backend builds on 6.5.
        if (type == QAccessible::Name) {
            return attached->property("name").toString();
        }
        if (type == QAccessible::Description) {
            return attached->property("description").toString();
        }
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        if (type == QAccessible::Identifier) {
            return attached->property("id").toString();
        }
#endif
        return {};
    }
    [[nodiscard]] QRect rect() const override { return item() != nullptr ? screenRectOf(*item()) : QRect{}; }
    [[nodiscard]] QAccessible::Role role() const override { return QAccessible::Table; }

    [[nodiscard]] QAccessible::State state() const override {
        QAccessible::State state;
        QQuickItem const* const self = item();
        if (self == nullptr) {
            state.invalid = true;
            return state;
        }
        state.focusable = self->activeFocusOnTab();
        state.focused = self->hasActiveFocus();
        state.invisible = !self->isVisible();
        state.multiSelectable = self->property("multiple").toBool();
        return state;
    }

    void* interface_cast(QAccessible::InterfaceType type) override {
        return type == QAccessible::TableInterface ? static_cast<QAccessibleTableInterface*>(this) : nullptr;
    }

    [[nodiscard]] QAccessibleInterface* caption() const override { return nullptr; }
    [[nodiscard]] QAccessibleInterface* summary() const override { return nullptr; }

    [[nodiscard]] QAccessibleInterface* cellAt(int row, int column) const override {
        QQuickItem* const table = item();
        if (table == nullptr || column < 0 || column >= columnCount()) {
            return nullptr;
        }
        Rows const rows{*table};
        // A covered cell is not shown: the cell that spans it stands for it.
        std::tie(row, column) = shownAt(rows, row, column);
        QQuickItem* const rowItem = rows.at(row);
        QQuickItem* const cellItem = rowItem != nullptr ? cellOf(*rowItem, column) : nullptr;
        if (cellItem == nullptr) {
            return nullptr;
        }
        auto const key = std::pair{row, column};
        if (auto const found = _cells.find(key); found != _cells.end()) {
            auto* const held = dynamic_cast<CellAccessible*>(QAccessible::accessibleInterface(found->second));
            if (held != nullptr && held->holds(rowItem, cellItem)) {
                return held;
            }
            QAccessible::deleteAccessibleInterface(found->second);
            _cells.erase(found);
        }
        // Qt's cache owns the cell from here; the table deletes it through the cache when it is replaced or the table
        // goes.
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): ownership passes to QAccessibleCache by registration.
        auto* const cell = new CellAccessible{CellAccessible::Place{
            .table = table, .row = rowItem, .cell = cellItem, .rowIndex = row, .column = column}};
        _cells.emplace(key, QAccessible::registerAccessibleInterface(cell));
        return cell;
    }

    [[nodiscard]] int selectedCellCount() const override {
        return static_cast<int>(selectedRows().size()) * columnCount();
    }
    [[nodiscard]] QList<QAccessibleInterface*> selectedCells() const override {
        QList<QAccessibleInterface*> cells;
        int const columns = columnCount();
        for (int const row : selectedRows()) {
            for (int column = 0; column < columns; ++column) {
                if (QAccessibleInterface* const cell = cellAt(row, column)) {
                    cells.append(cell);
                }
            }
        }
        return cells;
    }

    [[nodiscard]] QString columnDescription(int column) const override {
        QQuickItem* const header = item() != nullptr ? headerOf(*item(), column) : nullptr;
        QAccessibleInterface const* const node =
            header != nullptr ? QAccessible::queryAccessibleInterface(header) : nullptr;
        return node != nullptr ? node->text(QAccessible::Name) : QString{};
    }
    [[nodiscard]] QString rowDescription(int row) const override {
        QQuickItem* const rowItem = item() != nullptr ? Rows{*item()}.at(row) : nullptr;
        QAccessibleInterface const* const node =
            rowItem != nullptr ? QAccessible::queryAccessibleInterface(rowItem) : nullptr;
        return node != nullptr ? node->text(QAccessible::Name) : QString{};
    }

    [[nodiscard]] int selectedColumnCount() const override { return 0; }
    [[nodiscard]] int selectedRowCount() const override { return static_cast<int>(selectedRows().size()); }

    [[nodiscard]] int columnCount() const override {
        QQuickItem const* const table = item();
        if (table == nullptr) {
            return 0;
        }
        auto const columns = static_cast<int>(listOf(table->property("columns")).size());
        return columns > 0 ? columns : std::max(0, table->property("accessibleColumnCount").toInt());
    }
    [[nodiscard]] int rowCount() const override { return item() != nullptr ? Rows{*item()}.count() : 0; }

    [[nodiscard]] QList<int> selectedColumns() const override { return {}; }
    [[nodiscard]] QList<int> selectedRows() const override {
        QList<int> selected;
        if (item() == nullptr) {
            return selected;
        }
        Rows const rows{*item()};
        for (QQuickItem const* const row : rows.realized()) {
            if (row->property("selected").toBool()) {
                selected.append(rows.indexOf(*row));
            }
        }
        std::ranges::sort(selected);
        return selected;
    }
    [[nodiscard]] bool isColumnSelected(int /*column*/) const override { return false; }
    [[nodiscard]] bool isRowSelected(int row) const override { return selectedRows().contains(row); }

    // Selection is the application's, through the table's own keys and clicks; assistive technology reads it.
    bool selectRow(int /*row*/) override { return false; }
    bool selectColumn(int /*column*/) override { return false; }
    bool unselectRow(int /*row*/) override { return false; }
    bool unselectColumn(int /*column*/) override { return false; }

    void modelChange(QAccessibleTableModelChangeEvent* /*event*/) override { dropCells(); }

private:
    [[nodiscard]] QList<QQuickItem*> children() const {
        QList<QQuickItem*> nodes;
        if (item() != nullptr) {
            nodesUnder(*item(), nodes);
        }
        return nodes;
    }

    void dropCells() const {
        for (auto const& [key, cellId] : _cells) {
            QAccessible::deleteAccessibleInterface(cellId);
        }
        _cells.clear();
    }

    // The cells made so far, by row and column, as ids in Qt's cache.
    mutable std::map<std::pair<int, int>, QAccessible::Id> _cells;
};

QAccessibleInterface* tableFactory(QString const& /*className*/, QObject* object) {
    auto* const item = qobject_cast<QQuickItem*>(object);
    if (item == nullptr || item->metaObject()->indexOfProperty(kTableMarker) < 0 || !isNode(*item)) {
        return nullptr;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): Qt's cache takes the interface a factory returns.
    return new TableAccessible{*item};
}

}  // namespace

void installTableAccessibility() { QAccessible::installFactory(&tableFactory); }

void reportFocusCell(QQuickItem& table) {
    if (!QAccessible::isActive() || !table.hasActiveFocus()) {
        return;
    }
    QAccessibleInterface const* const node = QAccessible::queryAccessibleInterface(&table);
    QAccessibleInterface* const cell = node != nullptr ? node->focusChild() : nullptr;
    if (cell != nullptr) {
        QAccessibleEvent event{cell, QAccessible::Focus};
        QAccessible::updateAccessibility(&event);
    }
}

}  // namespace morph::qt_quick::detail
