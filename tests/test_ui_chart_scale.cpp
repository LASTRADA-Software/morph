// SPDX-License-Identifier: Apache-2.0

// A chart's axis arithmetic, exact: the padded range of its values, the ticks that label it, and the overflows that
// leave a chart without either.

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <limits>
#include <morph/ui/chart_scale.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <string>
#include <vector>

namespace ui = morph::ui;
namespace math = morph::math;

namespace {

constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();

math::Rational whole(std::int64_t value) { return math::Rational{value, math::DecimalPlaces{0}}; }

math::Rational fraction(std::int64_t numerator, std::int64_t denominator, std::uint32_t places) {
    return math::Rational{math::Numerator{numerator}, math::Denominator{denominator}, math::DecimalPlaces{places}};
}

// A range's ends in the exact `n/d` form.
std::string text(std::optional<ui::ChartRange> const& range) {
    return range ? std::format("{} .. {}", range->low, range->high) : std::string{"none"};
}

// The ticks' positions in the exact `n/d` form, then their places.
std::string text(std::optional<ui::ChartTicks> const& ticks) {
    if (!ticks) {
        return "none";
    }
    std::string out;
    for (math::Rational const& value : ticks->values) {
        out += (out.empty() ? "" : " ") + std::format("{}", value);
    }
    return std::format("{} @{}", out, ticks->places);
}

}  // namespace

TEST_CASE("A chart's power of ten is exact either side of one", "[ui][chart]") {
    CHECK(ui::chartPowerOfTen(3) == whole(1000));
    CHECK(ui::chartPowerOfTen(3).decimalPlaces.value == 0);
    CHECK(ui::chartPowerOfTen(0) == whole(1));
    CHECK(ui::chartPowerOfTen(-2) == fraction(1, 100, 2));
    CHECK(ui::chartPowerOfTen(-2).decimalPlaces.value == 2);
}

TEST_CASE("A chart's floor and ceiling round toward the right infinity on each side of zero", "[ui][chart]") {
    CHECK(ui::chartFloor(fraction(7, 2, 1)) == 3);
    CHECK(ui::chartFloor(fraction(-7, 2, 1)) == -4);
    CHECK(ui::chartFloor(whole(-3)) == -3);
    CHECK(ui::chartCeil(fraction(7, 2, 1)) == 4);
    CHECK(ui::chartCeil(fraction(-7, 2, 1)) == -3);
    CHECK(ui::chartCeil(whole(3)) == 3);
}

TEST_CASE("A chart's range pads its values by a twentieth of their span at each end", "[ui][chart]") {
    std::vector<math::Rational> const values{whole(40), whole(0), whole(100)};
    CHECK(text(ui::chartRange(values, 0)) == "-5 .. 105");
}

TEST_CASE("A chart with no values spans zero to one", "[ui][chart]") {
    CHECK(text(ui::chartRange({}, 2)) == "0 .. 1");
}

TEST_CASE("A chart whose values are all equal widens by one unit in the last place shown", "[ui][chart]") {
    std::vector<math::Rational> const values{whole(5), whole(5)};
    CHECK(text(ui::chartRange(values, 2)) == "499/100 .. 501/100");
    // Places beyond what a rational holds widen by its finest unit rather than by nothing.
    CHECK(text(ui::chartRange(values, 30)) ==
          "4999999999999999999/1000000000000000000 .. "
          "5000000000000000001/1000000000000000000");
}

TEST_CASE("A chart has no range when its span, padding or ends overflow", "[ui][chart]") {
    SECTION("the span") {
        std::vector<math::Rational> const values{whole(-kMax), whole(kMax)};
        CHECK(text(ui::chartRange(values, 0)) == "none");
    }
    SECTION("the padding") {
        // A twentieth of 10^-18 needs a denominator past the int64 range.
        std::vector<math::Rational> const values{whole(0), ui::chartPowerOfTen(-18)};
        CHECK(text(ui::chartRange(values, 18)) == "none");
    }
    SECTION("the upper end") {
        std::vector<math::Rational> const values{whole(kMax - 1), whole(kMax)};
        CHECK(text(ui::chartRange(values, 0)) == "none");
    }
    SECTION("the lower end") {
        std::vector<math::Rational> const values{whole(-kMax), whole(-kMax + 1)};
        CHECK(text(ui::chartRange(values, 0)) == "none");
    }
}

TEST_CASE("A chart's ticks take the largest 1-2-5 step that puts three on the axis", "[ui][chart]") {
    SECTION("whole steps") { CHECK(text(ui::chartTicks({.low = whole(-5), .high = whole(105)})) == "0 50 100 @0"); }
    SECTION("a step below one carries its places") {
        CHECK(text(ui::chartTicks({.low = fraction(1, 2, 1), .high = fraction(9, 10, 1)})) ==
              "1/2 3/5 7/10 4/5 9/10 @1");
    }
    SECTION("a negative axis") {
        CHECK(text(ui::chartTicks({.low = fraction(-9, 10, 1), .high = fraction(-1, 2, 1)})) ==
              "-9/10 -4/5 -7/10 -3/5 -1/2 @1");
    }
    SECTION("a step of two where five would put only two") {
        CHECK(text(ui::chartTicks({.low = whole(1), .high = whole(14)})) == "2 4 6 8 10 12 14 @0");
        CHECK(text(ui::chartTicks({.low = whole(1), .high = whole(9)})) == "2 4 6 8 @0");
    }
    SECTION("the widest axis stops at a step of 10^18") {
        auto const ticks = ui::chartTicks({.low = whole(0), .high = whole(kMax)});
        REQUIRE(ticks);
        CHECK(ticks->values.size() == 10);
        CHECK(ticks->values.back() == whole(9'000'000'000'000'000'000));
        CHECK(ticks->places == 0);
    }
}

TEST_CASE("A chart has no ticks on an empty, reversed, too narrow or overflowing axis", "[ui][chart]") {
    CHECK(text(ui::chartTicks({.low = whole(1), .high = whole(1)})) == "none");
    CHECK(text(ui::chartTicks({.low = whole(2), .high = whole(1)})) == "none");
    CHECK(text(ui::chartTicks({.low = whole(-kMax), .high = whole(kMax)})) == "none");
    // Two multiples of 10^-18 and no finer step to try.
    CHECK(text(ui::chartTicks({.low = whole(0), .high = ui::chartPowerOfTen(-18)})) == "none");
    // 50 over a step of 5 * 10^-18 overflows before a step putting three is found.
    CHECK(text(ui::chartTicks({.low = whole(50),
                               .high = fraction((50 * 100'000'000'000'000'000) + 1, 100'000'000'000'000'000, 17)})) ==
          "none");
}

namespace {

// A log axis's ticks with each value's own places: `n/d:places`.
std::string placed(std::optional<ui::ChartTicks> const& ticks) {
    if (!ticks) {
        return "none";
    }
    std::string out;
    for (math::Rational const& value : ticks->values) {
        out += (out.empty() ? "" : " ") + std::format("{}:{}", value, value.decimalPlaces.value);
    }
    return out;
}

}  // namespace

// Mutation: pad a log axis by the linear rule (0.063 to 63 then spans -3.0 to 66.2, not 0.05 to 100).
TEST_CASE("A log axis runs from the 1-2-5 step strictly below its least value to the one strictly above its greatest",
          "[ui][chart]") {
    std::vector<math::Rational> const sieve{fraction(63, 1000, 3), whole(63)};
    CHECK(text(ui::chartLogRange(sieve)) == "1/20 .. 100");
    // A value on a step is inside the plot, not on its edge.
    std::vector<math::Rational> const decades{whole(1), whole(100)};
    CHECK(text(ui::chartLogRange(decades)) == "1/2 .. 200");
    std::vector<math::Rational> const one{whole(2)};
    CHECK(text(ui::chartLogRange(one)) == "1 .. 5");
    std::vector<math::Rational> const fives{whole(5), whole(50)};
    CHECK(text(ui::chartLogRange(fives)) == "2 .. 100");
    CHECK(text(ui::chartLogRange({})) == "1 .. 10");
}

TEST_CASE("A log axis has no range for a value at or below 0 or an end beyond 10^-18 or 5 x 10^18", "[ui][chart]") {
    std::vector<math::Rational> const zero{whole(0), whole(5)};
    CHECK(text(ui::chartLogRange(zero)) == "none");
    std::vector<math::Rational> const negative{whole(-1)};
    CHECK(text(ui::chartLogRange(negative)) == "none");
    // 10^-18 needs 5 x 10^-19 below it.
    std::vector<math::Rational> const tiny{ui::chartPowerOfTen(-18)};
    CHECK(text(ui::chartLogRange(tiny)) == "none");
    // 2 x 10^-18 has 10^-18 below it.
    std::vector<math::Rational> const smallest{fraction(2, 1'000'000'000'000'000'000, 18)};
    CHECK(text(ui::chartLogRange(smallest)) == "1/1000000000000000000 .. 1/200000000000000000");
    // 5 x 10^18 needs 10^19 above it.
    std::vector<math::Rational> const huge{whole(5'000'000'000'000'000'000)};
    CHECK(text(ui::chartLogRange(huge)) == "none");
    std::vector<math::Rational> const largest{whole(4'000'000'000'000'000'000)};
    CHECK(text(ui::chartLogRange(largest)) == "2000000000000000000 .. 5000000000000000000");
}

// Mutation: drop the stride (a 37-decade axis then has 37 ticks).
TEST_CASE("A log axis's ticks are its powers of ten, at most 10, else its 1-2-5 steps, else its linear ticks",
          "[ui][chart]") {
    SECTION("powers of ten, each at its own places") {
        CHECK(placed(ui::chartLogTicks({.low = fraction(1, 20, 2), .high = whole(100)})) == "1/10:1 1:0 10:0 100:0");
    }
    SECTION("the powers whose exponent is a multiple of the least stride leaving ten or fewer") {
        auto const ticks = ui::chartLogTicks({.low = ui::chartPowerOfTen(-18), .high = ui::chartPowerOfTen(18)});
        REQUIRE(ticks);
        // A stride of 3 leaves 13 (-18 to 18); 4 leaves 9 (-16 to 16).
        CHECK(ticks->values.size() == 9);
        CHECK(ticks->values.front() == ui::chartPowerOfTen(-16));
        CHECK(ticks->values.back() == ui::chartPowerOfTen(16));
    }
    SECTION("1, 2 and 5 times a power where fewer than three powers lie inside") {
        CHECK(placed(ui::chartLogTicks({.low = fraction(1, 2, 1), .high = whole(2)})) == "1/2:1 1:0 2:0");
        CHECK(placed(ui::chartLogTicks({.low = fraction(1, 20, 2), .high = whole(2)})) ==
              "1/20:2 1/10:1 1/5:1 1/2:1 1:0 2:0");
    }
    SECTION("the linear ticks where fewer than three 1-2-5 steps lie inside") {
        CHECK(placed(ui::chartLogTicks({.low = whole(3), .high = whole(4)})) == "3:1 7/2:1 4:1");
    }
    SECTION("none on a range that is no log axis") {
        CHECK(placed(ui::chartLogTicks({.low = whole(0), .high = whole(10)})) == "none");
        CHECK(placed(ui::chartLogTicks({.low = whole(10), .high = whole(10)})) == "none");
    }
}

// Platform: a power of ten is placed from its exact factors of ten, never through log10, so these compare exactly.
// Mutation: place every value at std::log10(realOf(value)) (0.001 is then -2.9999999999999996 on some platforms).
TEST_CASE("A log axis places a power of ten at its exponent exactly, and other values at their logarithm",
          "[ui][chart]") {
    CHECK(ui::chartLogPosition(whole(1)) == 0.0);
    CHECK(ui::chartLogPosition(whole(1000)) == 3.0);
    CHECK(ui::chartLogPosition(fraction(1, 1000, 3)) == -3.0);
    CHECK(ui::chartLogPosition(ui::chartPowerOfTen(-18)) == -18.0);
    CHECK(ui::chartLogPosition(ui::chartPowerOfTen(18)) == 18.0);
    // The rest may differ between platforms in the last binary place only.
    CHECK(ui::chartLogPosition(whole(2)) == Catch::Approx(0.30102999566398120).epsilon(1e-15));
    CHECK(ui::chartLogPosition(fraction(63, 1000, 3)) == Catch::Approx(-1.2006594505464183).epsilon(1e-15));
    CHECK(ui::chartLogPosition(fraction(1, 20, 2)) == Catch::Approx(-1.3010299956639812).epsilon(1e-15));
}

TEST_CASE("A chart counts a label's characters as code points", "[ui][chart]") {
    CHECK(ui::chartCodePoints("") == 0);
    CHECK(ui::chartCodePoints("mm") == 2);
    CHECK(ui::chartCodePoints("\xC2\xB5m") == 2);
    CHECK(ui::chartCodePoints("\xE2\x88\x92"
                              "1 SD") == 5);
}

// Mutation: count the last edge as beyond the bins (15 is then `above`), or compute the bin through `double` (0.3 is
// then in the bin from 0.2, as (0.3 - 0.1) / 0.1 is 1.9999999999999998 in binary).
TEST_CASE("A histogram counts each value into the bin it starts, the last bin closed, exactly", "[ui][chart]") {
    std::vector<math::Rational> const values = {whole(0),  fraction(5, 2, 1),     fraction(49999, 10000, 4),
                                                whole(5),  fraction(999, 100, 2), whole(10),
                                                whole(15), fraction(-1, 10, 1),   fraction(151, 10, 1)};
    std::optional<ui::ChartBins> const bins = ui::chartHistogram(values, whole(0), whole(5), 3);
    REQUIRE(bins.has_value());
    CHECK(bins->counts == std::vector<std::int64_t>{3, 2, 2});
    CHECK(bins->below == 1);
    CHECK(bins->above == 1);
    std::vector<math::Rational> const tenths = {fraction(2, 10, 1), fraction(3, 10, 1)};
    std::optional<ui::ChartBins> const fine = ui::chartHistogram(tenths, fraction(1, 10, 1), fraction(1, 10, 1), 3);
    REQUIRE(fine.has_value());
    CHECK(fine->counts == std::vector<std::int64_t>{0, 1, 1});
}

// Mutation: accept a width of 0 or a count past 1000 (each then counts).
TEST_CASE("A histogram refuses a width not above 0 and a count outside 1 to 1000", "[ui][chart]") {
    std::vector<math::Rational> const values = {whole(1)};
    CHECK_FALSE(ui::chartHistogram(values, whole(0), whole(0), 3).has_value());
    CHECK_FALSE(ui::chartHistogram(values, whole(0), whole(-1), 3).has_value());
    CHECK_FALSE(ui::chartHistogram(values, whole(0), whole(1), 0).has_value());
    CHECK(ui::chartHistogram(values, whole(0), whole(1), 1000).has_value());
    CHECK_FALSE(ui::chartHistogram(values, whole(0), whole(1), 1001).has_value());
    CHECK_FALSE(ui::chartHistogram(std::vector<math::Rational>{whole(kMax)}, whole(-kMax), whole(1), 3).has_value());
}

// Mutation: take the quartiles at the nearest rank (q1 of 1 to 4 is then 1 or 2, not 1.75), or reach the whiskers
// past 1.5 times the box (100 is then inside).
TEST_CASE("A box plot takes definition 7 quartiles and Tukey's whiskers, exactly", "[ui][chart]") {
    std::vector<math::Rational> const four = {whole(4), whole(1), whole(3), whole(2)};
    std::optional<ui::ChartBoxStats> const interpolated = ui::chartBoxStats(four);
    REQUIRE(interpolated.has_value());
    CHECK(interpolated->q1 == fraction(175, 100, 2));
    CHECK(interpolated->median == fraction(25, 10, 1));
    CHECK(interpolated->q3 == fraction(325, 100, 2));
    CHECK(interpolated->low == whole(1));
    CHECK(interpolated->high == whole(4));
    CHECK(interpolated->outliers.empty());
    std::vector<math::Rational> const skewed = {whole(1), whole(2), whole(3), whole(4), whole(100), whole(-6)};
    std::optional<ui::ChartBoxStats> const stats = ui::chartBoxStats(skewed);
    REQUIRE(stats.has_value());
    // Sorted -6 1 2 3 4 100: q1 at h = 1.25 is 1.25, the median 2.5, q3 at h = 3.75 is 3.75; the fences are -2.5 and
    // 7.5.
    CHECK(stats->q1 == fraction(125, 100, 2));
    CHECK(stats->median == fraction(25, 10, 1));
    CHECK(stats->q3 == fraction(375, 100, 2));
    CHECK(stats->low == whole(1));
    CHECK(stats->high == whole(4));
    CHECK(stats->outliers == std::vector<math::Rational>{whole(-6), whole(100)});
    std::optional<ui::ChartBoxStats> const one = ui::chartBoxStats(std::vector<math::Rational>{whole(7)});
    REQUIRE(one.has_value());
    CHECK(one->low == whole(7));
    CHECK(one->q1 == whole(7));
    CHECK(one->high == whole(7));
    CHECK_FALSE(ui::chartBoxStats(std::vector<math::Rational>{}).has_value());
}

namespace {

// @p count points placed by index, each of value 0.
std::vector<ui::ChartReduceItem> flat(std::size_t count) {
    return std::vector<ui::ChartReduceItem>(count,
                                            ui::ChartReduceItem{.x = std::nullopt, .y = whole(0), .marked = false});
}

}  // namespace

// Mutation: reduce from 1000 points on (1000 points then lose some), or keep only each run's ends (the spike and the
// dip are then lost).
TEST_CASE("A series of 1000 points keeps them all; past that each run keeps its ends and its extremes",
          "[ui][chart]") {
    CHECK(ui::chartReduce(flat(1000)).size() == 1000);
    std::vector<ui::ChartReduceItem> rising;
    rising.reserve(1001);
    for (std::int64_t index = 0; index < 1001; ++index) {
        rising.push_back(ui::ChartReduceItem{.x = std::nullopt, .y = whole(index), .marked = false});
    }
    // Runs of 4 or 5 points, each keeping its first, which is its least, and its last, which is its greatest.
    std::vector<std::size_t> const kept = ui::chartReduce(rising);
    CHECK(kept.size() == 500);
    CHECK(std::vector<std::size_t>(kept.begin(), kept.begin() + 6) == std::vector<std::size_t>{0, 3, 4, 7, 8, 11});
    CHECK(kept.back() == 1000);
    std::vector<ui::ChartReduceItem> spiked = flat(2000);
    spiked.at(502).y = whole(7);
    spiked.at(503).y = whole(-7);
    std::vector<std::size_t> const spikes = ui::chartReduce(spiked);
    // Runs of 8: 496 to 503 keeps 496, 502 (its greatest), 503 (its least and its last).
    std::vector<std::size_t> near;
    std::ranges::copy_if(spikes, std::back_inserter(near),
                         [](std::size_t index) { return index >= 495 && index <= 512; });
    CHECK(near == std::vector<std::size_t>{495, 496, 502, 503, 504, 511, 512});
    CHECK(spikes.size() == 501);
}

// Mutation: drop the marked points, the first gap of a run, or the extremes of `x` (each is then missing).
TEST_CASE("A reduced series keeps every marked point, the start of every gap and its extremes of x", "[ui][chart]") {
    std::vector<ui::ChartReduceItem> items = flat(2000);
    items.at(1201).marked = true;
    for (std::size_t index = 1505; index <= 1510; ++index) {
        items.at(index).y = std::nullopt;
    }
    std::vector<std::size_t> const kept = ui::chartReduce(items);
    CHECK(std::ranges::contains(kept, 1201));
    CHECK(std::ranges::contains(kept, 1505));
    CHECK_FALSE(std::ranges::contains(kept, 1506));
    CHECK(kept.size() == 502);
    // A scatter in no order of x: its greatest x, 2002, is the 1163rd point, inside a run.
    std::vector<ui::ChartReduceItem> scattered;
    scattered.reserve(2003);
    for (std::int64_t index = 0; index < 2003; ++index) {
        scattered.push_back(ui::ChartReduceItem{.x = whole((index * 31) % 2003), .y = whole(1), .marked = false});
    }
    std::vector<std::size_t> const shown = ui::chartReduce(scattered);
    CHECK(std::ranges::contains(shown, 1163));
    CHECK(shown.size() == 501);
}
