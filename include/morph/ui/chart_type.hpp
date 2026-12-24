// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <morph/export.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../util/rational.hpp"
#include "view.hpp"

/// @file
/// @brief Application series types: a chart series whose `style` is `<application>.<type>`, drawn as the built-in
///        shapes a function of the application composes from its points while the chart is lowered.
///
/// Specified in `docs/spec/ui/interpreter.md`, "Application series types". A backend never sees an application type:
/// the lowering hands it lines, points, bars, bands and marks, which every backend already draws.

namespace morph::ui {

/// @brief The most series a chart draws, a composed shape counting as one.
inline constexpr std::size_t kChartMaxSeries = 4;

/// @brief The most bytes in an application series type's name.
inline constexpr std::size_t kChartTypeMaxName = 64;

/// @brief One point an application series type is given, or one point of a shape it composes, in exact values.
struct ChartTypePoint {
    /// @brief Its position on the horizontal axis: its `x` (a number, or an instant's milliseconds since the epoch),
    ///        or its index where the chart's points sit at their index.
    math::Rational at;
    /// @brief Its value in the chart's unit; none is a gap, which no line joins across.
    std::optional<math::Rational> y;
    /// @brief Its label on the horizontal axis; empty for none.
    std::string xLabel;
    /// @brief Engaged: the point is marked, in this tone.
    std::optional<Tone> tone;
    /// @brief Text drawn beside the point; empty for none.
    std::string note;
};

/// @brief The built-in shape a composed series is drawn as.
enum class ChartShapeKind : std::uint8_t {
    Line,    ///< Points joined by a line, as a `line` series.
    Points,  ///< Points never joined, as a `scatter` series.
    Bars,    ///< A bar from the baseline to each value, as a `bars` series.
};

/// @brief One shape an application series type composes: a series of a built-in kind.
struct ChartShape {
    /// @brief How it is drawn.
    ChartShapeKind kind = ChartShapeKind::Line;
    /// @brief Its name in the legend; empty takes the document series' `label`. A composition of two or more shapes
    ///        names each, and no two alike.
    std::string label;
    /// @brief Its points, in order.
    std::vector<ChartTypePoint> points;
};

/// @brief A band an application series type composes: the value axis shaded between two values, in the chart's unit.
struct ChartShapeBand {
    /// @brief Where it starts; below `to`.
    math::Rational from;
    /// @brief Where it ends.
    math::Rational to;
    /// @brief Its label, drawn inside it; empty for none.
    std::string label;
    /// @brief Its colour.
    Tone tone = Tone::Neutral;
};

/// @brief What an application series type draws in place of one series.
struct ChartComposition {
    /// @brief The shapes, in drawing order: 1 to `kChartMaxSeries`, within the room the chart's other series leave.
    std::vector<ChartShape> shapes;
    /// @brief The bands, drawn with the chart's own and counted against the same limit, `kChartMaxBands`.
    std::vector<ChartShapeBand> bands;
};

/// @brief An application series type: the shapes one series draws, composed from the points it read.
///
/// It is called on the thread that lowers the chart, once each time the chart recomputes, with the points read as a
/// `line` series' are (the last `kChartMaxRead`, reduced to `kChartMaxDrawn` with extremes and marks kept, each value
/// in the chart's unit). It may throw: the series is then drawn as its points unjoined, and the failure reported.
using ChartComposer = std::function<ChartComposition(std::span<ChartTypePoint const> points)>;

/// @brief Whether @p name has the form of an application series type: `<application>.<type>`, two parts joined by
///        one dot, each an ASCII letter followed by ASCII letters, digits, `_` or `-`, at most `kChartTypeMaxName`
///        bytes in all. No built-in `style` has a dot, so the two never meet.
/// @param name The name.
/// @return Whether it has that form.
[[nodiscard]] MORPH_API bool chartTypeName(std::string_view name) noexcept;

/// @brief Registers an application series type for the rest of this process. A name is registered once: there is no
///        unregistering, so a document that loaded against it is drawn by it for as long as it is mounted.
/// @param name     The type's name, `<application>.<type>`.
/// @param composer What it draws.
/// @return False, registering nothing, when @p name does not have the form `chartTypeName` checks, @p composer is
///         empty, or the name is already registered in this process.
[[nodiscard]] MORPH_API bool registerChartType(std::string name, ChartComposer const& composer);

/// @brief Whether an application series type is registered in this process.
/// @param name The type's name.
/// @return Whether it is.
[[nodiscard]] MORPH_API bool chartTypeRegistered(std::string_view name);

/// @brief The composer of an application series type registered in this process.
/// @param name The type's name.
/// @return It; empty when the name is not registered.
[[nodiscard]] MORPH_API ChartComposer chartTypeComposer(std::string_view name);

}  // namespace morph::ui
