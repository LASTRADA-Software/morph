// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QtQml/qqmlregistration.h>

#include <QList>
#include <QObject>
#include <QVariantList>
#include <QtTypes>

/// @file
/// @brief The C++ side of a Qt Quick table's column fit: the stretch columns are solved by `ui::stretchWidths`.

namespace morph::qt_quick::detail {

/// Fits a table's stretch columns to the width left to them, for `MorphTable.qml` (`MorphColumnFit`). QML measures the
/// columns, which it alone can, and the rule is `ui::stretchWidths`, the one the mount and the terminal solve with. A
/// call is synchronous inside the binding that asks, so the widths follow a measure in the same frame.
class ColumnFit : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(MorphColumnFit)
    QML_SINGLETON

public:
    /// A fit with no parent; each engine makes its own.
    /// @param parent The owning object, or null.
    explicit ColumnFit(QObject* parent = nullptr);

    /// The widths of a table's stretch columns in @p room, by `ui::stretchWidths`.
    ///
    /// The solver works in whole steps of 1/64 px, the unit Qt measures text in, so a width measured from a font is a
    /// whole number of steps and nothing of it is lost: each measure is rounded up to a step, and the room down. When
    /// the columns fill the room, the last one also takes the part of a step the room has over, so the widths add up
    /// to @p room exactly.
    /// @param columns The stretch columns in layout order, each a map of `natural`, `least` and `floor` (pixels),
    ///        `weight` (from 1) and `shrink` (a bool).
    /// @param room The width in pixels left after the columns that do not stretch; a negative room is 0.
    /// @return One width in pixels per column.
    Q_INVOKABLE [[nodiscard]] QList<qreal> stretchWidths(QVariantList const& columns, qreal room) const;
};

}  // namespace morph::qt_quick::detail
