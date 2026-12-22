// SPDX-License-Identifier: Apache-2.0

#include "qt_quick/column_fit.hpp"

#include <QList>
#include <QString>
#include <QVariant>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <morph/ui/stretch_columns.hpp>
#include <numeric>
#include <vector>

namespace morph::qt_quick::detail {

namespace {

// Qt measures text in 1/64 px, so a width measured from a font is a whole number of these steps.
constexpr qreal kStepsPerPixel = 64;

/// @p steps as a count of steps, 0 for none or for a value that is not a number, and saturated at the largest int.
int saturatedSteps(qreal steps) {
    if (std::isnan(steps) || steps <= 0) {
        return 0;
    }
    return steps >= static_cast<qreal>(std::numeric_limits<int>::max()) ? std::numeric_limits<int>::max()
                                                                        : static_cast<int>(steps);
}

int stepsUp(qreal pixels) { return saturatedSteps(std::ceil(pixels * kStepsPerPixel)); }

int stepsDown(qreal pixels) { return saturatedSteps(std::floor(pixels * kStepsPerPixel)); }

}  // namespace

ColumnFit::ColumnFit(QObject* parent) : QObject{parent} {}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): QML calls it on the singleton the engine makes
QList<qreal> ColumnFit::stretchWidths(QVariantList const& columns, qreal room) const {
    std::vector<ui::StretchColumn> stretching;
    stretching.reserve(static_cast<std::size_t>(columns.size()));
    for (QVariant const& entry : columns) {
        QVariantMap const column = entry.toMap();
        stretching.push_back(ui::StretchColumn{.natural = stepsUp(column.value(QStringLiteral("natural")).toReal()),
                                               .least = stepsUp(column.value(QStringLiteral("least")).toReal()),
                                               .floor = stepsUp(column.value(QStringLiteral("floor")).toReal()),
                                               .weight = column.value(QStringLiteral("weight")).toInt(),
                                               .shrink = column.value(QStringLiteral("shrink")).toBool()});
    }
    qreal const left = std::isnan(room) ? qreal{0} : std::max<qreal>(room, 0);
    int const roomSteps = stepsDown(left);
    std::vector<int> const steps = ui::stretchWidths(stretching, roomSteps);
    QList<qreal> widths;
    widths.reserve(columns.size());
    for (int const width : steps) {
        widths.push_back(width / kStepsPerPixel);
    }
    // A fit that fills the room adds up to its whole steps; one that leaves every column at its floor is wider than
    // the room, and a room past what an int counts keeps whole steps.
    qreal const over = left - (roomSteps / kStepsPerPixel);
    if (std::accumulate(steps.begin(), steps.end(), std::int64_t{0}) == roomSteps && over < 1 / kStepsPerPixel &&
        !widths.isEmpty()) {
        widths.back() += over;
    }
    return widths;
}

}  // namespace morph::qt_quick::detail
