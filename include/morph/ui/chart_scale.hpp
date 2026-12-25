// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "../util/rational.hpp"

/// @file
/// @brief The exact arithmetic of a chart's axes, linear or logarithmic: the padded range of its values, the ticks
///        that label it, and where a value lies on a logarithmic axis.
///
/// Specified in `docs/spec/ui/interpreter.md`, "Charts". Everything here is `math::Rational`; a chart converts to
/// `double` only once its range and ticks are known, so no label is derived from a rounded position.

namespace morph::ui {

/// @brief The most horizontal reference lines a chart draws, and the most vertical ones.
inline constexpr std::size_t kChartMaxLines = 16;
/// @brief The most bands a chart draws.
inline constexpr std::size_t kChartMaxBands = 8;
/// @brief The most ticks a document gives one axis.
inline constexpr std::size_t kChartMaxTicks = 24;
/// @brief The most code points in a given tick's label.
inline constexpr std::size_t kChartMaxTickLabel = 32;

/// @brief How many code points a UTF-8 text holds: its bytes that do not continue a sequence.
/// @param text The text.
/// @return The count.
[[nodiscard]] inline std::size_t chartCodePoints(std::string_view text) {
    static constexpr unsigned kContinuationMask = 0xC0U;
    static constexpr unsigned kContinuation = 0x80U;
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char byte) {
        return (static_cast<unsigned>(static_cast<unsigned char>(byte)) & kContinuationMask) != kContinuation;
    }));
}

/// @brief One axis of a chart: its ends, exact.
struct ChartRange {
    /// @brief The lower end.
    math::Rational low;
    /// @brief The upper end.
    math::Rational high;
};

/// @brief The ticks of a value axis: their positions and the places they are shown at.
struct ChartTicks {
    /// @brief The positions, ascending.
    std::vector<math::Rational> values;
    /// @brief The decimal places of the step between them: 0 for a step of 1 or more.
    std::uint32_t places = 0;
};

/// @brief Ten to a power, exactly.
/// @param exponent The power, from -18 to 18.
/// @return `10^exponent`, tagged with as many places as it has after the point.
[[nodiscard]] inline math::Rational chartPowerOfTen(int exponent) {
    if (exponent >= 0) {
        return math::Rational{math::detail::powerOfTen(static_cast<std::uint32_t>(exponent)), math::DecimalPlaces{0}};
    }
    auto const places = static_cast<std::uint32_t>(-exponent);
    return math::Rational{math::Numerator{1}, math::Denominator{math::detail::powerOfTen(places)},
                          math::DecimalPlaces{places}};
}

/// @brief The greatest integer not above a rational.
/// @param value The rational.
/// @return Its floor.
[[nodiscard]] inline std::int64_t chartFloor(math::Rational const& value) {
    std::int64_t const quotient = value.numerator / value.denominator;
    return value.numerator % value.denominator != 0 && value.numerator < 0 ? quotient - 1 : quotient;
}

/// @brief The least integer not below a rational.
/// @param value The rational.
/// @return Its ceiling.
[[nodiscard]] inline std::int64_t chartCeil(math::Rational const& value) {
    std::int64_t const quotient = value.numerator / value.denominator;
    return value.numerator % value.denominator != 0 && value.numerator > 0 ? quotient + 1 : quotient;
}

/// @brief Which ends of an axis `chartRange` widens; a span of zero is widened at both whatever this says.
struct ChartPadding {
    /// @brief Whether the lower end is widened.
    bool low = true;
    /// @brief Whether the upper end is widened.
    bool high = true;
};

/// @brief The axis that holds every value, widened by 5 % of their span at each end so the outermost value is
///        inside the plot rather than on its edge.
///
/// A span of zero is widened by one unit in the last of @p places either side; no values at all give 0 to 1.
/// @param values The values the axis must hold.
/// @param places The places a value is shown at, which size the widening of a zero span; at most 18.
/// @param padding The ends to widen; the default widens both.
/// @return The range, or empty when the arithmetic overflows.
[[nodiscard]] inline std::optional<ChartRange> chartRange(std::span<math::Rational const> values, std::uint32_t places,
                                                          ChartPadding padding = {}) {
    if (values.empty()) {
        return ChartRange{.low = math::Rational{0, math::DecimalPlaces{0}},
                          .high = math::Rational{1, math::DecimalPlaces{0}}};
    }
    auto const [lowest, highest] = std::ranges::minmax(values);
    auto const span = math::checkedSub(highest, lowest);
    if (!span) {
        return std::nullopt;
    }
    static math::Rational const kTwenty{20, math::DecimalPlaces{0}};
    auto const pad = span->numerator == 0 ? std::expected<math::Rational, math::RationalError>{chartPowerOfTen(
                                                -static_cast<int>(std::min(places, math::kMaxDecimalPlaces)))}
                                          : math::checkedDiv(*span, kTwenty);
    if (!pad) {
        return std::nullopt;
    }
    bool const flat = span->numerator == 0;
    auto const low = flat || padding.low ? math::checkedSub(lowest, *pad)
                                         : std::expected<math::Rational, math::RationalError>{lowest};
    auto const high = flat || padding.high ? math::checkedAdd(highest, *pad)
                                           : std::expected<math::Rational, math::RationalError>{highest};
    if (!low || !high) {
        return std::nullopt;
    }
    return ChartRange{.low = *low, .high = *high};
}

/// @brief How many multiples of @p step lie in @p range, ends included.
/// @param range The range.
/// @param step  The step, positive.
/// @return The count, or empty when the arithmetic overflows.
[[nodiscard]] inline std::optional<std::int64_t> chartTickCount(ChartRange const& range, math::Rational const& step) {
    auto const first = math::checkedDiv(range.low, step);
    auto const last = math::checkedDiv(range.high, step);
    if (!first || !last) {
        return std::nullopt;
    }
    return chartFloor(*last) - chartCeil(*first) + 1;
}

/// @brief The largest step of 1, 2 or 5 × 10ᵏ, at most @p power's power of ten, that puts three or more multiples in
///        @p range.
/// @param range The axis.
/// @param power The exponent to start from: the least power of ten not below the range's span.
/// @return The step and its exponent, or empty when none down to 10⁻¹⁸ does or the arithmetic overflows.
[[nodiscard]] inline std::optional<std::pair<math::Rational, int>> chartTickStep(ChartRange const& range, int power) {
    static constexpr int kLowest = -18;
    static constexpr std::array<std::int64_t, 3> kMantissas = {5, 2, 1};
    // Steps in descending order: 10^power, then 5, 2 and 1 times each lower power.
    for (int exponent = power; exponent >= kLowest; --exponent) {
        for (std::int64_t const mantissa : kMantissas) {
            if (exponent == power && mantissa != 1) {
                continue;
            }
            auto const step =
                math::checkedMul(math::Rational{mantissa, math::DecimalPlaces{0}}, chartPowerOfTen(exponent));
            std::optional<std::int64_t> const count =
                step ? chartTickCount(range, *step) : std::optional<std::int64_t>{};
            if (!count) {
                return std::nullopt;
            }
            if (*count >= 3) {
                return std::pair{*step, exponent};
            }
        }
    }
    return std::nullopt;
}

/// @brief The ticks of a value axis: the multiples, inside @p range, of the largest step of 1, 2 or 5 × 10ᵏ that
///        puts three or more there.
///
/// Three to six ticks, except where a step of 5 × 10ᵏ would put two and the next, 2 × 10ᵏ, puts seven or eight.
/// @param range The axis, its high end above its low end.
/// @return The ticks, or empty when the range is too narrow for a step of 10⁻¹⁸ or the arithmetic overflows.
[[nodiscard]] inline std::optional<ChartTicks> chartTicks(ChartRange const& range) {
    static constexpr int kLowest = -18;
    static constexpr int kHighest = 18;
    auto const span = math::checkedSub(range.high, range.low);
    if (!span || span->numerator <= 0) {
        return std::nullopt;
    }
    int power = kLowest;
    while (power < kHighest && chartPowerOfTen(power) < *span) {
        ++power;
    }
    std::optional<std::pair<math::Rational, int>> const step = chartTickStep(range, power);
    if (!step) {
        return std::nullopt;
    }
    auto const first = math::checkedDiv(range.low, step->first);
    auto const last = math::checkedDiv(range.high, step->first);
    if (!first || !last) {
        return std::nullopt;
    }
    ChartTicks ticks{.values = {}, .places = step->second < 0 ? static_cast<std::uint32_t>(-step->second) : 0U};
    for (std::int64_t index = chartCeil(*first); index <= chartFloor(*last); ++index) {
        auto const value = math::checkedMul(math::Rational{index, math::DecimalPlaces{0}}, step->first);
        if (!value) {
            return std::nullopt;
        }
        ticks.values.push_back(*value);
    }
    return ticks;
}

/// @brief How an axis places its values.
enum class ChartScale : std::uint8_t {
    Linear,  ///< At the value itself.
    Log,     ///< At the value's decimal logarithm; holds values above 0 only.
};

/// @brief `mantissa × 10^exponent`, exactly, tagged with the places it has after the point.
/// @param mantissa The mantissa: 1, 2 or 5.
/// @param exponent The power of ten.
/// @return The value, or empty when @p exponent lies outside -18 to 18 or the value does not fit.
[[nodiscard]] inline std::optional<math::Rational> chartLogStep(std::int64_t mantissa, int exponent) {
    static constexpr int kLowest = -18;
    static constexpr int kHighest = 18;
    if (exponent < kLowest || exponent > kHighest) {
        return std::nullopt;
    }
    auto value = math::checkedMul(math::Rational{mantissa, math::DecimalPlaces{0}}, chartPowerOfTen(exponent));
    if (!value) {
        return std::nullopt;
    }
    value->decimalPlaces = math::DecimalPlaces{exponent < 0 ? static_cast<std::uint32_t>(-exponent) : 0U};
    return *value;
}

/// @brief The exponent of the greatest power of ten not above @p value.
/// @param value The value, above 0.
/// @return The exponent, or empty when it lies outside -18 to 18.
[[nodiscard]] inline std::optional<int> chartDecade(math::Rational const& value) {
    static constexpr int kLowest = -18;
    static constexpr int kHighest = 18;
    if (value.numerator <= 0 || value < chartPowerOfTen(kLowest)) {
        return std::nullopt;
    }
    int exponent = kLowest;
    while (exponent < kHighest && !(value < chartPowerOfTen(exponent + 1))) {
        ++exponent;
    }
    return exponent;
}

/// @brief The axis of a logarithmic scale that holds every value: from the largest 1, 2 or 5 × 10ᵏ strictly below the
///        least to the least one strictly above the greatest, so the outermost value is inside the plot.
///
/// No values at all give 1 to 10.
/// @param values The values the axis must hold, each above 0.
/// @return The range, or empty when a value is not above 0 or an end lies beyond 10⁻¹⁸ or 5 × 10¹⁸.
[[nodiscard]] inline std::optional<ChartRange> chartLogRange(std::span<math::Rational const> values) {
    if (values.empty()) {
        return ChartRange{.low = math::Rational{1, math::DecimalPlaces{0}},
                          .high = math::Rational{10, math::DecimalPlaces{0}}};
    }
    static constexpr std::array<std::int64_t, 3> kMantissas = {1, 2, 5};
    auto const [lowest, highest] = std::ranges::minmax(values);
    std::optional<int> const low = chartDecade(lowest);
    std::optional<int> const high = chartDecade(highest);
    if (!low || !high) {
        return std::nullopt;
    }
    // Ascending candidates of the two decades around each end: the last one below the least value is the greatest,
    // the first one above the greatest value the least.
    std::optional<math::Rational> below;
    for (int exponent = *low - 1; exponent <= *low; ++exponent) {
        for (std::int64_t const mantissa : kMantissas) {
            std::optional<math::Rational> const step = chartLogStep(mantissa, exponent);
            if (step && *step < lowest) {
                below = step;
            }
        }
    }
    std::optional<math::Rational> above;
    for (int exponent = *high; exponent <= *high + 1 && !above; ++exponent) {
        for (std::int64_t const mantissa : kMantissas) {
            std::optional<math::Rational> const step = chartLogStep(mantissa, exponent);
            if (step && highest < *step && !above) {
                above = step;
            }
        }
    }
    if (!below || !above) {
        return std::nullopt;
    }
    return ChartRange{.low = *below, .high = *above};
}

/// @brief The ticks of a logarithmic axis: its powers of ten, ends included; where more than 10 lie there, those whose
///        exponent is a multiple of the least stride leaving 10 or fewer. Where fewer than three powers lie there,
///        every 1, 2 and 5 × 10ᵏ inside it, and where those are fewer than three too, `chartTicks` of the same range.
///
/// Each value is tagged with its own places (`0.05` with two, `20` with none), and `places` is 0.
/// @param range The axis, its low end above 0 and below its high end.
/// @return The ticks, or empty when the range is not one or `chartTicks` finds none.
[[nodiscard]] inline std::optional<ChartTicks> chartLogTicks(ChartRange const& range) {
    static constexpr int kLowest = -18;
    static constexpr int kHighest = 18;
    static constexpr std::size_t kMostPowers = 10;
    if (range.low.numerator <= 0 || !(range.low < range.high)) {
        return std::nullopt;
    }
    auto const inside = [&range](math::Rational const& value) {
        return !(value < range.low) && !(range.high < value);
    };
    std::vector<int> powers;
    for (int exponent = kLowest; exponent <= kHighest; ++exponent) {
        if (inside(chartPowerOfTen(exponent))) {
            powers.push_back(exponent);
        }
    }
    ChartTicks ticks;
    if (powers.size() >= 3) {
        int stride = 1;
        auto const kept = [&powers](int every) {
            return static_cast<std::size_t>(
                std::ranges::count_if(powers, [every](int exponent) { return exponent % every == 0; }));
        };
        while (kept(stride) > kMostPowers) {
            ++stride;
        }
        for (int const exponent : powers) {
            if (exponent % stride == 0) {
                ticks.values.push_back(chartPowerOfTen(exponent));
            }
        }
        return ticks;
    }
    static constexpr std::array<std::int64_t, 3> kMantissas = {1, 2, 5};
    for (int exponent = kLowest; exponent <= kHighest; ++exponent) {
        for (std::int64_t const mantissa : kMantissas) {
            std::optional<math::Rational> const step = chartLogStep(mantissa, exponent);
            if (step && inside(*step)) {
                ticks.values.push_back(*step);
            }
        }
    }
    if (ticks.values.size() >= 3) {
        return ticks;
    }
    std::optional<ChartTicks> linear = chartTicks(range);
    if (!linear) {
        return std::nullopt;
    }
    for (math::Rational& value : linear->values) {
        value.decimalPlaces = math::DecimalPlaces{linear->places};
    }
    linear->places = 0;
    return linear;
}

/// @brief The most bins `chartHistogram` counts into, which is also the most points a `bars`, `histogram` or `box`
///        series draws.
inline constexpr std::size_t kChartMaxBins = 1000;

/// @brief How many values fall in each bin of a histogram of equal bins, and how many fall outside them.
struct ChartBins {
    /// @brief The count of each bin, in order of its lower edge.
    std::vector<std::int64_t> counts;
    /// @brief The values below the first bin's lower edge.
    std::int64_t below = 0;
    /// @brief The values above the last bin's upper edge.
    std::int64_t above = 0;
};

/// @brief Counts values into @p count bins of equal @p width from @p from: bin *i* holds the values *v* with
///        `from + i × width ≤ v < from + (i + 1) × width`, and the last bin also holds the value equal to its upper
///        edge, so `[from, from + count × width]` is covered whole.
///
/// The bin of a value is `⌊(v − from) ÷ width⌋`, computed exactly, so a value on an edge lands in the same bin on
/// every platform. A server that bins for a chart's `histogram` series counts with this, so the bins it sends and
/// the bins a reader is told about agree.
/// @param values The values.
/// @param from   The first bin's lower edge.
/// @param width  Each bin's width, above 0.
/// @param count  The number of bins, 1 to `kChartMaxBins`.
/// @return The counts, or empty when @p width is not above 0, @p count lies outside 1 to `kChartMaxBins`, or the
///         arithmetic overflows.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the first bin's start, then the bins' width, as a histogram is
// described.
[[nodiscard]] inline std::optional<ChartBins> chartHistogram(std::span<math::Rational const> values,
                                                             math::Rational const& from, math::Rational const& width,
                                                             std::size_t count) {
    // NOLINTEND(bugprone-easily-swappable-parameters)
    if (width.numerator <= 0 || count == 0 || count > kChartMaxBins) {
        return std::nullopt;
    }
    ChartBins bins{.counts = std::vector<std::int64_t>(count, 0), .below = 0, .above = 0};
    auto const last = static_cast<std::int64_t>(count);
    for (math::Rational const& value : values) {
        auto const offset = math::checkedSub(value, from);
        auto const steps = offset ? math::checkedDiv(*offset, width) : offset;
        if (!steps) {
            return std::nullopt;
        }
        if (steps->numerator < 0) {
            ++bins.below;
            continue;
        }
        std::int64_t const bin = chartFloor(*steps);
        if (bin < last) {
            ++bins.counts.at(static_cast<std::size_t>(bin));
        } else if (*steps == math::Rational{last, math::DecimalPlaces{0}}) {
            ++bins.counts.back();
        } else {
            ++bins.above;
        }
    }
    return bins;
}

/// @brief The five numbers of a box plot and the values beyond its whiskers.
struct ChartBoxStats {
    /// @brief The lower whisker's end: the least value at or above `q1 − 1.5 × (q3 − q1)`.
    math::Rational low;
    /// @brief The first quartile.
    math::Rational q1;
    /// @brief The median.
    math::Rational median;
    /// @brief The third quartile.
    math::Rational q3;
    /// @brief The upper whisker's end: the greatest value at or below `q3 + 1.5 × (q3 − q1)`.
    math::Rational high;
    /// @brief The values below `low` or above `high`, ascending.
    std::vector<math::Rational> outliers;
};

/// @brief The quantile @p quantile of sorted values by linear interpolation between the closest ranks (Hyndman and
///        Fan's definition 7, the default of R and of NumPy): with `h = (n − 1) × quantile`, `x[⌊h⌋] + (h − ⌊h⌋) ×
///        (x[⌊h⌋ + 1] − x[⌊h⌋])`, counting from 0.
/// @param sorted   The values, ascending.
/// @param quantile The quantile, from 0 to 1.
/// @return The quantile, or empty when there are no values or the arithmetic overflows.
[[nodiscard]] inline std::optional<math::Rational> chartQuantile(std::vector<math::Rational> const& sorted,
                                                                 math::Rational const& quantile) {
    if (sorted.empty()) {
        return std::nullopt;
    }
    auto const position = math::checkedMul(
        math::Rational{static_cast<std::int64_t>(sorted.size()) - 1, math::DecimalPlaces{0}}, quantile);
    if (!position) {
        return std::nullopt;
    }
    auto const rank = static_cast<std::size_t>(chartFloor(*position));
    math::Rational const& below = sorted.at(rank);
    if (rank + 1 >= sorted.size()) {
        return below;
    }
    auto const fraction =
        math::checkedSub(*position, math::Rational{static_cast<std::int64_t>(rank), math::DecimalPlaces{0}});
    auto const step = math::checkedSub(sorted.at(rank + 1), below);
    auto const part = fraction && step ? math::checkedMul(*fraction, *step) : fraction;
    auto const value = part ? math::checkedAdd(below, *part) : part;
    if (!value) {
        return std::nullopt;
    }
    return *value;
}

/// @brief The box plot of values: the quartiles by `chartQuantile` (definition 7), the whiskers at the most extreme
///        values within 1.5 times the interquartile range of the box (Tukey's rule), and the values beyond them.
///
/// Computed exactly, so the five numbers agree on every platform. A server that sends a chart's `box` series computes
/// them with this, so the box a reader sees is the one this rule names.
/// @param values The values, in any order.
/// @return The statistics, or empty when there are no values or the arithmetic overflows.
[[nodiscard]] inline std::optional<ChartBoxStats> chartBoxStats(std::span<math::Rational const> values) {
    if (values.empty()) {
        return std::nullopt;
    }
    std::vector<math::Rational> sorted(values.begin(), values.end());
    std::ranges::sort(sorted);
    static math::Rational const kQuarter{math::Numerator{1}, math::Denominator{4}, math::DecimalPlaces{2}};
    static math::Rational const kHalf{math::Numerator{1}, math::Denominator{2}, math::DecimalPlaces{1}};
    static math::Rational const kThreeQuarters{math::Numerator{3}, math::Denominator{4}, math::DecimalPlaces{2}};
    static math::Rational const kReach{math::Numerator{3}, math::Denominator{2}, math::DecimalPlaces{1}};
    std::optional<math::Rational> const lowerQuartile = chartQuantile(sorted, kQuarter);
    std::optional<math::Rational> const median = chartQuantile(sorted, kHalf);
    std::optional<math::Rational> const upperQuartile = chartQuantile(sorted, kThreeQuarters);
    if (!lowerQuartile || !median || !upperQuartile) {
        return std::nullopt;
    }
    auto const spread = math::checkedSub(*upperQuartile, *lowerQuartile);
    auto const reach = spread ? math::checkedMul(*spread, kReach) : spread;
    auto const lowFence = reach ? math::checkedSub(*lowerQuartile, *reach) : reach;
    auto const highFence = reach ? math::checkedAdd(*upperQuartile, *reach) : reach;
    if (!lowFence || !highFence) {
        return std::nullopt;
    }
    ChartBoxStats stats{.low = *lowerQuartile,
                        .q1 = *lowerQuartile,
                        .median = *median,
                        .q3 = *upperQuartile,
                        .high = *upperQuartile,
                        .outliers = {}};
    bool lowSet = false;
    for (math::Rational const& value : sorted) {
        if (value < *lowFence || *highFence < value) {
            stats.outliers.push_back(value);
            continue;
        }
        if (!lowSet) {
            stats.low = value;
            lowSet = true;
        }
        stats.high = value;
    }
    // A quartile is interpolated between two values, so every value within the fences can lie on one side of it.
    stats.low = std::min(stats.low, stats.q1);
    stats.high = std::max(stats.high, stats.q3);
    return stats;
}

/// @brief The most points of a line or scatter series a chart draws; a longer series is reduced by `chartReduce`.
inline constexpr std::size_t kChartMaxDrawn = 1000;

/// @brief The runs `chartReduce` divides a long series into, each keeping at most four points of its own.
inline constexpr std::size_t kChartReduceRuns = kChartMaxDrawn / 4;

/// @brief The most points of a line or scatter series a chart reads; past it, it reads the last ones.
inline constexpr std::size_t kChartMaxRead = 100000;

/// @brief What `chartReduce` reads of one point.
struct ChartReduceItem {
    /// @brief Its `x`; none when the series is placed by index.
    std::optional<math::Rational> x;
    /// @brief Its value; none is a gap.
    std::optional<math::Rational> y;
    /// @brief Whether a tone or a note marks it.
    bool marked = false;
};

/// @brief The first of the least and of the greatest of a run of values, by index; what `chartReduce` keeps of a run.
struct ChartExtremes {
    /// @brief The index of the first least value; none before a value is taken.
    std::optional<std::size_t> least;
    /// @brief The index of the first greatest value; none before a value is taken.
    std::optional<std::size_t> greatest;
    /// @brief The least value taken; none before a value is taken.
    std::optional<math::Rational> leastValue;
    /// @brief The greatest value taken; none before a value is taken.
    std::optional<math::Rational> greatestValue;

    /// @brief Takes one value, which replaces an extreme only when strictly beyond it, so the first one stays.
    /// @param index The value's index.
    /// @param value The value.
    void take(std::size_t index, math::Rational const& value) {
        if (!leastValue || value < *leastValue) {
            least = index;
            leastValue = value;
        }
        if (!greatestValue || *greatestValue < value) {
            greatest = index;
            greatestValue = value;
        }
    }

    /// @brief Marks the indexes of both extremes, where taken, as kept.
    /// @param keep One flag per point; the extremes' flags are set.
    void markIn(std::vector<bool>& keep) const {
        for (std::optional<std::size_t> const extreme : {least, greatest}) {
            if (extreme) {
                keep.at(*extreme) = true;
            }
        }
    }
};

/// @brief The points a long line or scatter series keeps: what its pixels can show, its extremes and its marks.
///
/// A series of at most `kChartMaxDrawn` points keeps every one. A longer one of *n* points is divided into
/// `kChartReduceRuns` runs of consecutive points, run *r* holding the points `⌊r × n ÷ runs⌋` up to but not
/// including `⌊(r + 1) × n ÷ runs⌋`. Each run keeps its first and its last point and the first of its least and of
/// its greatest values. Wherever they are, the series also keeps every marked point, the first gap of every run of
/// gaps (so no line joins across it), and the first of its least and of its greatest `x`. Values are compared
/// exactly, so the same points are kept on every platform, and the kept points hold the series' least and greatest
/// value and `x`, so the axes are those of the whole series.
/// @param items The series' points, in order.
/// @return The indexes of the points kept, ascending.
[[nodiscard]] inline std::vector<std::size_t> chartReduce(std::span<ChartReduceItem const> items) {
    std::size_t const count = items.size();
    std::vector<std::size_t> kept;
    if (count <= kChartMaxDrawn) {
        kept.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            kept.push_back(index);
        }
        return kept;
    }
    std::vector<bool> keep(count, false);
    ChartExtremes xExtremes;
    // Before the first point a value is taken to precede it, so a series that starts with a gap keeps that gap.
    bool previousHasValue = true;
    std::size_t index = 0;
    for (ChartReduceItem const& item : items) {
        if (item.marked || (!item.y && previousHasValue)) {
            keep.at(index) = true;
        }
        if (item.x) {
            xExtremes.take(index, *item.x);
        }
        previousHasValue = item.y.has_value();
        ++index;
    }
    xExtremes.markIn(keep);
    for (std::size_t run = 0; run < kChartReduceRuns; ++run) {
        std::size_t const begin = run * count / kChartReduceRuns;
        std::size_t const end = (run + 1) * count / kChartReduceRuns;
        keep.at(begin) = true;
        keep.at(end - 1) = true;
        ChartExtremes yExtremes;
        std::size_t place = begin;
        for (ChartReduceItem const& item : items.subspan(begin, end - begin)) {
            if (item.y) {
                yExtremes.take(place, *item.y);
            }
            ++place;
        }
        yExtremes.markIn(keep);
    }
    for (std::size_t at = 0; at < count; ++at) {
        if (keep.at(at)) {
            kept.push_back(at);
        }
    }
    return kept;
}

/// @brief Where a value lies on a logarithmic axis: its decimal logarithm.
///
/// The factors of ten of the numerator and the denominator are counted exactly, so a power of ten is placed at its
/// exponent exactly on every platform; what remains goes through `std::log10`, whose last binary place may differ
/// between platforms.
/// @param value The value, above 0.
/// @return Its decimal logarithm.
[[nodiscard]] inline double chartLogPosition(math::Rational const& value) {
    std::int64_t numerator = value.numerator;
    std::int64_t denominator = value.denominator;
    int exponent = 0;
    while (numerator % 10 == 0 && numerator != 0) {
        numerator /= 10;
        ++exponent;
    }
    while (denominator % 10 == 0) {
        denominator /= 10;
        --exponent;
    }
    auto position = static_cast<double>(exponent);
    if (numerator != 1) {
        position += std::log10(static_cast<double>(numerator));
    }
    if (denominator != 1) {
        position -= std::log10(static_cast<double>(denominator));
    }
    return position;
}

}  // namespace morph::ui
