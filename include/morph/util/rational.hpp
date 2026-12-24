// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file util/rational.hpp
/// @brief Exact rational arithmetic for morph model/action values.
///
/// `morph::math::Rational` is a small, value-semantic, trivially-copyable
/// struct representing the rational number `numerator/denominator` with
/// `std::int64_t` components. It carries a runtime decimal-precision tag,
/// `decimalPlaces`, as a strong type (`DecimalPlaces`). Arithmetic is
/// *exact* — sums, differences, products, and quotients are reduced to
/// canonical form with no floating-point rounding error. The precision tag
/// affects only decimal scaling (`Rational::fromFloat`) and rounding
/// (`Rational::toDouble`, formatting); it never changes a stored value.
///
/// Adapted from LASTRADA `JPMath/Rational.hpp`, with the `boxed` strong-type
/// dependency replaced by a self-contained `DecimalPlaces` and a Glaze wire
/// codec added so the type round-trips through the morph JSON wire with its
/// invariants restored on read.
///
/// The precision is supplied at construction. There is intentionally no
/// default — every call site states the precision it intends, e.g.
/// `Rational{1, 3, DecimalPlaces{9}}`. Precision is capped at
/// `kMaxDecimalPlaces` (18, the largest `k` for which `10^k` fits in
/// `int64_t`); out-of-range values assert in debug and clamp into
/// `[0, kMaxDecimalPlaces]` in release. Zero decimal places is a legal
/// precision — a whole-number quantity (e.g. a JPY/KRW amount) carries no
/// fractional digit at all.
///
/// @par Cross-precision arithmetic
/// Binary arithmetic propagates `std::max` of the two operands'
/// `decimalPlaces` — the wider precision wins. Comparison (`<=>`, `==`) is
/// purely value-based on the canonical `(numerator, denominator)` pair and
/// ignores `decimalPlaces` entirely.
///
/// @par Invariants
/// Every public operation that produces a `Rational` restores:
///   - `denominator > 0` (strictly positive — never zero, never negative)
///   - `gcd(|numerator|, denominator) == 1`
///   - canonical zero is `0/1`
///   - `0 <= decimalPlaces.value <= kMaxDecimalPlaces`
///
/// All sign lives in the numerator.
///
/// @par Error handling
/// The struct never throws. Operations that may fail (zero divisor,
/// non-finite floating-point input, overflow during decimal scaling) return
/// `std::expected<Rational, RationalError>`. `operator/` and `reciprocal`
/// return `expected`; `operator+`, `operator-`, `operator*` on plain
/// `Rational` pairs cannot fail and return a bare `Rational`.
///
/// Overflow is *not* one of the conditions those channels report: all four
/// operations saturate at `±INT64_MAX/1` and log, and `operator/`'s `expected`
/// reports a zero divisor only — an overflowing quotient still comes back as a
/// success holding a clamped value. `checkedAdd`, `checkedSub`, `checkedMul`
/// and `checkedDiv` are the exact-or-nothing forms for callers that must
/// branch on it.
///
/// @par Mixed-type expressions
/// Whenever an arithmetic expression contains an
/// `std::expected<Rational, RationalError>` sub-expression or a
/// floating-point operand, the whole expression evaluates to
/// `std::expected<Rational, RationalError>`. The float operand is lifted via
/// `Rational::fromFloat` — its precision is taken from the Rational
/// operand's `getDecimalPlaces()`. Errors short-circuit left to right.
///
/// @code{.cpp}
///     using morph::math::DecimalPlaces;
///     using morph::math::Rational;
///     auto const a = Rational{7, 2, DecimalPlaces{9}};
///     auto const b = Rational{2, DecimalPlaces{9}};
///     auto const c = Rational{1, 2, DecimalPlaces{9}};
///     auto result = a / b + c * 3.5;
///     // decltype(result) == std::expected<Rational, RationalError>
/// @endcode
///
/// @par Formatting
/// `std::format` support is split by the supplied spec:
///   - empty spec `"{}"`          -> exact rational form (`"n/d"`, or `"n"` when integer)
///   - non-empty spec `"{:.3f}"`  -> delegated to `std::formatter<double>` on `toDouble()`
///
/// @par Wire format
/// Over the morph JSON wire a `Rational` travels as the object
/// `{"num":617,"den":50,"dp":2}`. Reading goes through the canonicalising
/// constructor, so a non-canonical payload (`1234/100`) or a hostile one
/// (`den == 0`, out-of-range `dp`) always lands as a valid, reduced value.
///
/// @note Negating a `Rational` built from `INT64_MIN` overflows; avoid that
///       extreme value in code (the wire codec clamps it away for untrusted
///       input).
/// @note Comparison is exact over the full int64 range (128-bit cross
///       products). Arithmetic, however, has the usual fixed-width envelope:
///       `+`, `-`, `*` overflow int64 when reduced cross terms exceed ~2^63
///       (e.g. sums over large coprime denominators). Keep operands within
///       the decimal-scaled ranges the precision tags imply.

#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <glaze/glaze.hpp>
#include <limits>
#include <morph/core/logger.hpp>
#include <morph/core/payload_shape_tag.hpp>
#include <morph/export.hpp>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace morph::math {

/// @brief Strong type for a decimal-precision count.
///
/// Prevents the precision from being confused with a numerator or a
/// denominator at a call site: `Rational{1, 3, DecimalPlaces{9}}`.
struct DecimalPlaces {
    /// @brief Raw digit count. Rational's invariant keeps it in [0, kMaxDecimalPlaces].
    std::uint32_t value{};

    constexpr DecimalPlaces() noexcept = default;

    /// @brief Explicit so a bare integer never silently becomes a precision.
    /// @param raw The digit count to box.
    constexpr explicit DecimalPlaces(std::uint32_t raw) noexcept : value{raw} {}

    /// @brief Value ordering/equality on the raw digit count.
    /// @param other Precision to compare against.
    /// @return The ordering of the two raw counts.
    [[nodiscard]] constexpr auto operator<=>(const DecimalPlaces& other) const noexcept = default;
};

/// @brief Strong type for a Rational numerator.
///
/// Prevents numerator/denominator argument swapping at construction sites.
struct Numerator {
    /// @brief Raw signed integer value.
    std::int64_t value{};

    constexpr Numerator() noexcept = default;

    /// @brief Explicit so the type must be spelled out.
    /// @param raw The integer to box as a numerator.
    constexpr explicit Numerator(std::int64_t raw) noexcept : value{raw} {}
};

/// @brief Strong type for a Rational denominator.
///
/// Prevents numerator/denominator argument swapping at construction sites.
struct Denominator {
    /// @brief Raw signed integer value; must never be zero after canonicalisation.
    std::int64_t value{};

    constexpr Denominator() noexcept = default;

    /// @brief Explicit so the type must be spelled out.
    /// @param raw The integer to box as a denominator.
    constexpr explicit Denominator(std::int64_t raw) noexcept : value{raw} {}
};

/// @brief Largest decimal precision the type supports: `10^18` is the
///        greatest power of ten that fits in `std::int64_t`.
inline constexpr std::uint32_t kMaxDecimalPlaces = 18;

/// @brief Error states reachable through `Rational` operations.
enum class RationalError : std::uint8_t {
    DivisionByZero,  ///< Divisor numerator is zero (operator/, reciprocal, From).
    NotFinite,       ///< Floating-point input was NaN or +/-Inf (fromFloat only).
    Overflow,        ///< Result or an intermediate term exceeds int64_t range
                     ///< (`fromFloat`, and the `checked*` arithmetic helpers
                     ///< `checkedAdd`/`checkedSub`/`checkedMul`/`checkedDiv`).
                     ///< Never produced by `dividedBy`/`operator/`, which
                     ///< saturate on overflow and report only `DivisionByZero`.
};

/// @brief Rule for resolving a value sitting exactly halfway between the two
///        nearest results when rounding to a decimal scale.
///
/// morph's decimal *display* path (`morph::units::detail::formatRationalDecimal`)
/// rounds half away from zero, and that is why it is the default here: a value
/// reconciled to its declared precision with `HalfAwayFromZero` renders as the
/// same digits the submitter was shown before sending it. `HalfEven` exists for
/// a caller bound to banker's rounding (the default in IEEE 754-2008 decimal,
/// Python `decimal` and JSR-354, because half-away-from-zero biases a long sum
/// upward) and knowingly trades that agreement away.
enum class RoundingMode : std::uint8_t {
    HalfAwayFromZero,  ///< Ties go to the neighbour of larger magnitude: `1.25 -> 1.3`, `-1.25 -> -1.3`.
    HalfEven,          ///< Ties go to the neighbour whose last kept digit is even: `1.25 -> 1.2`, `1.35 -> 1.4`.
};

namespace detail {

/// @brief Per-thread clamp counter, scoped by `WireClampScope`.
/// @return Reference to this thread's counter.
[[nodiscard]] MORPH_API std::size_t& wireClampCounter() noexcept;

}  // namespace detail

/// @brief Observes whether any `Rational` had to be clamped while decoding
///        inside this scope.
///
/// Decoding a `Rational` cannot fail. `setWire` rebuilds through the
/// canonicalising constructor, which clamps rather than rejects, so
/// `{"num":5,"den":0,"dp":2}` becomes a perfectly plausible `5/1` and nothing
/// downstream can tell the value was altered.
///
/// This makes that observable at the point where it matters -- around a decode
/// -- without giving `Rational` an opinion about what should happen next.
/// Whether a clamped value is a protocol violation to reject or a harmless
/// normalisation depends on whether the caller is reading a trusted local
/// value or an untrusted payload off a socket, and only the decoding layer
/// knows which:
///
/// @code
/// morph::math::WireClampScope clamps;
/// if (auto err = glz::read<opts>(action, json)) { ... }
/// if (clamps.clamped() != 0) {
///     // reject the payload
/// }
/// @endcode
///
/// Thread-local and scoped: a decode is synchronous on one thread, and a
/// nested decode must not steal its parent's count.
class WireClampScope {
public:
    /// @brief Starts a fresh count, saving any enclosing scope's.
    WireClampScope() noexcept : _saved{detail::wireClampCounter()} { detail::wireClampCounter() = 0; }

    WireClampScope(const WireClampScope&) = delete;
    WireClampScope& operator=(const WireClampScope&) = delete;
    WireClampScope(WireClampScope&&) = delete;
    WireClampScope& operator=(WireClampScope&&) = delete;

    /// @brief Folds this scope's count back into the enclosing one.
    ~WireClampScope() { detail::wireClampCounter() += _saved; }

    /// @brief How many `Rational` values were clamped so far in this scope.
    /// @return The clamp count.
    [[nodiscard]] std::size_t clamped() const noexcept { return detail::wireClampCounter(); }

private:
    std::size_t _saved;
};

namespace detail {

/// @brief Clamps a raw precision into `[0, kMaxDecimalPlaces]` silently — for
///        untrusted wire input.
///
/// The lower bound is `0`, not `1`: zero decimal places is a legal precision
/// (a whole-number quantity, e.g. a JPY/KRW amount with no fractional
/// subunit). `rawDecimalPlaces` is unsigned, so there is no below-zero case
/// to clamp; only the upper bound can ever fire.
[[nodiscard]] constexpr std::uint32_t clampWireDecimalPlaces(std::uint32_t rawDecimalPlaces) noexcept {
    if (rawDecimalPlaces > kMaxDecimalPlaces) {
        return kMaxDecimalPlaces;
    }
    return rawDecimalPlaces;
}

/// @brief Clamps like `clampWireDecimalPlaces` but asserts in debug — for
///        call sites that state a precision in code, where out-of-range is a bug.
[[nodiscard]] constexpr std::uint32_t clampDecimalPlaces(std::uint32_t rawDecimalPlaces) noexcept {
    assert(rawDecimalPlaces <= kMaxDecimalPlaces);
    return clampWireDecimalPlaces(rawDecimalPlaces);
}

/// @brief Whether `lhs + rhs` would overflow `std::int64_t`.
///
/// Asks *before* performing the addition. Detecting overflow by doing it and
/// inspecting the result is undefined behaviour for signed types, so the
/// question has to be answered from the operands alone.
/// @param lhs Left addend.
/// @param rhs Right addend.
/// @return `true` if the sum is not representable.
[[nodiscard]] constexpr bool addOverflows(std::int64_t lhs, std::int64_t rhs) noexcept {
    constexpr auto maxValue = std::numeric_limits<std::int64_t>::max();
    constexpr auto minValue = std::numeric_limits<std::int64_t>::min();
    if (rhs > 0 && lhs > maxValue - rhs) {
        return true;
    }
    return rhs < 0 && lhs < minValue - rhs;
}

/// @brief Whether `lhs - rhs` would overflow `std::int64_t`.
/// @param lhs Minuend.
/// @param rhs Subtrahend.
/// @return `true` if the difference is not representable.
[[nodiscard]] constexpr bool subOverflows(std::int64_t lhs, std::int64_t rhs) noexcept {
    constexpr auto maxValue = std::numeric_limits<std::int64_t>::max();
    constexpr auto minValue = std::numeric_limits<std::int64_t>::min();
    if (rhs < 0 && lhs > maxValue + rhs) {
        return true;
    }
    return rhs > 0 && lhs < minValue + rhs;
}

/// @brief Whether `lhs * rhs` would overflow `std::int64_t`.
///
/// Division-based rather than a wide-product comparison so it stays valid in a
/// constant expression on every supported compiler (MSVC has no `__int128`).
/// @param lhs Left factor.
/// @param rhs Right factor.
/// @return `true` if the product is not representable.
[[nodiscard]] constexpr bool mulOverflows(std::int64_t lhs, std::int64_t rhs) noexcept {
    constexpr auto maxValue = std::numeric_limits<std::int64_t>::max();
    constexpr auto minValue = std::numeric_limits<std::int64_t>::min();
    if (lhs == 0 || rhs == 0) {
        return false;
    }
    // -1 is the one factor whose product can overflow without either operand
    // being large: -1 * INT64_MIN has no positive counterpart.
    if (lhs == -1) {
        return rhs == minValue;
    }
    if (rhs == -1) {
        return lhs == minValue;
    }
    if (lhs > 0) {
        return rhs > 0 ? lhs > maxValue / rhs : rhs < minValue / lhs;
    }
    return rhs > 0 ? lhs < minValue / rhs : lhs < maxValue / rhs;
}

/// @brief An unsigned 128-bit integer as two 64-bit limbs.
///
/// The high limb comes first, so the defaulted comparison orders by value. Every operation on it is portable limb
/// arithmetic, the same code on every compiler: a `__int128` branch would leave the limb code to the compilers that
/// lack one, where a mistake would pass every Linux test and fail only on Windows. The checked operations return an
/// empty optional rather than wrap.
struct U128 {
    /// @brief The high 64 bits.
    std::uint64_t hi{};
    /// @brief The low 64 bits.
    std::uint64_t lo{};
    /// @brief Orders by value.
    /// @return The ordering.
    [[nodiscard]] constexpr auto operator<=>(const U128&) const noexcept = default;
};

/// @brief Multiplies two u64 exactly into 128 bits.
/// @param lhs Left factor.
/// @param rhs Right factor.
/// @return The exact product.
[[nodiscard]] constexpr U128 mulU64(std::uint64_t lhs, std::uint64_t rhs) noexcept {
    constexpr std::uint64_t mask = 0xffffffffULL;
    auto const lhsLow = lhs & mask;
    auto const lhsHigh = lhs >> 32U;
    auto const rhsLow = rhs & mask;
    auto const rhsHigh = rhs >> 32U;
    auto const lowLow = lhsLow * rhsLow;
    auto const lowHigh = lhsLow * rhsHigh;
    auto const highLow = lhsHigh * rhsLow;
    auto const highHigh = lhsHigh * rhsHigh;
    auto const mid = (lowLow >> 32U) + (lowHigh & mask) + (highLow & mask);
    return U128{.hi = highHigh + (lowHigh >> 32U) + (highLow >> 32U) + (mid >> 32U),
                .lo = (mid << 32U) | (lowLow & mask)};
}

/// @brief The sum of two 128-bit integers.
/// @param lhs Left addend.
/// @param rhs Right addend.
/// @return The sum, or empty when it does not fit 128 bits.
[[nodiscard]] constexpr std::optional<U128> checkedAddU128(U128 lhs, U128 rhs) noexcept {
    constexpr auto maxLimb = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t const low = lhs.lo + rhs.lo;
    std::uint64_t const carry = low < lhs.lo ? 1U : 0U;
    if (rhs.hi > maxLimb - lhs.hi) {
        return std::nullopt;
    }
    std::uint64_t const high = lhs.hi + rhs.hi;
    if (carry > maxLimb - high) {
        return std::nullopt;
    }
    return U128{.hi = high + carry, .lo = low};
}

/// @brief The difference of two 128-bit integers, modulo 2^128.
/// @param lhs Minuend.
/// @param rhs Subtrahend.
/// @return `lhs - rhs`, wrapped when @p rhs is the larger.
[[nodiscard]] constexpr U128 wrappingSubU128(U128 lhs, U128 rhs) noexcept {
    std::uint64_t const borrow = lhs.lo < rhs.lo ? 1U : 0U;
    return U128{.hi = lhs.hi - rhs.hi - borrow, .lo = lhs.lo - rhs.lo};
}

/// @brief The difference of two 128-bit integers.
/// @param lhs Minuend.
/// @param rhs Subtrahend.
/// @return The difference, or empty when @p rhs is the larger.
[[nodiscard]] constexpr std::optional<U128> checkedSubU128(U128 lhs, U128 rhs) noexcept {
    if (lhs < rhs) {
        return std::nullopt;
    }
    return wrappingSubU128(lhs, rhs);
}

/// @brief The product of two 128-bit integers.
/// @param lhs Left factor.
/// @param rhs Right factor.
/// @return The product, or empty when it does not fit 128 bits.
[[nodiscard]] constexpr std::optional<U128> checkedMulU128(U128 lhs, U128 rhs) noexcept {
    if (lhs.hi != 0 && rhs.hi != 0) {
        return std::nullopt;
    }
    // At most one high limb is non-zero, so the cross term is one 64x64 product that must fit the high limb.
    U128 const cross = lhs.hi != 0 ? mulU64(lhs.hi, rhs.lo) : mulU64(lhs.lo, rhs.hi);
    if (cross.hi != 0) {
        return std::nullopt;
    }
    return checkedAddU128(mulU64(lhs.lo, rhs.lo), U128{.hi = cross.lo, .lo = 0});
}

/// @brief A 128-bit integer shifted left by one bit, the top bit dropped.
/// @param value The integer.
/// @return `value * 2` modulo 2^128.
[[nodiscard]] constexpr U128 shiftLeftOneU128(U128 value) noexcept {
    return U128{.hi = (value.hi << 1U) | (value.lo >> 63U), .lo = value.lo << 1U};
}

/// @brief A quotient and a remainder.
struct U128Division {
    /// @brief The quotient, truncated.
    U128 quotient;
    /// @brief The remainder, below the divisor.
    U128 remainder;
};

/// @brief Divides two 128-bit integers with remainder.
/// @param dividend The dividend.
/// @param divisor  The divisor.
/// @return The quotient and remainder, or empty when @p divisor is zero.
[[nodiscard]] constexpr std::optional<U128Division> divModU128(U128 dividend, U128 divisor) noexcept {
    if (divisor == U128{}) {
        return std::nullopt;
    }
    if (dividend.hi == 0 && divisor.hi == 0) {
        return U128Division{.quotient = U128{.hi = 0, .lo = dividend.lo / divisor.lo},
                            .remainder = U128{.hi = 0, .lo = dividend.lo % divisor.lo}};
    }
    // Restoring binary long division, one bit of the dividend at a time. After j bits the remainder is below both
    // the divisor and 2^j, so shifting the next bit in never drops a set top bit.
    U128 quotient{};
    U128 remainder{};
    for (std::uint32_t step = 0; step < 128U; ++step) {
        std::uint32_t const bit = 127U - step;
        std::uint64_t const limb = bit >= 64U ? dividend.hi : dividend.lo;
        std::uint64_t const incoming = (limb >> (bit % 64U)) & 1U;
        remainder = shiftLeftOneU128(remainder);
        remainder.lo |= incoming;
        quotient = shiftLeftOneU128(quotient);
        if (remainder >= divisor) {
            remainder = wrappingSubU128(remainder, divisor);
            quotient.lo |= 1U;
        }
    }
    return U128Division{.quotient = quotient, .remainder = remainder};
}

/// @brief A 128-bit integer shifted right.
/// @param value The integer.
/// @param count The bits to shift by, below 128.
/// @return `value / 2^count`, truncated.
[[nodiscard]] constexpr U128 shiftRightU128(U128 value, std::uint32_t count) noexcept {
    if (count == 0) {
        return value;
    }
    if (count >= 64U) {
        return U128{.hi = 0, .lo = value.hi >> (count - 64U)};
    }
    return U128{.hi = value.hi >> count, .lo = (value.lo >> count) | (value.hi << (64U - count))};
}

/// @brief The integer square root of a 128-bit integer.
///
/// Digit by digit in base 4: each step decides one bit of the root from the remainder, with no division and no
/// rounding, so the result is exactly the floor.
/// @param value The integer.
/// @return `floor(sqrt(value))`, which fits 64 bits.
[[nodiscard]] constexpr std::uint64_t isqrtU128(U128 value) noexcept {
    U128 remainder = value;
    U128 root{};
    U128 bit{.hi = std::uint64_t{1} << 62U, .lo = 0};
    while (bit > remainder) {
        bit = shiftRightU128(bit, 2);
    }
    while (bit != U128{}) {
        // `root + bit` fits: `root` is the root found so far shifted left by one bit past `bit`'s half position,
        // below 2^65, and `bit` is at most 2^126.
        U128 const trial = checkedAddU128(root, bit).value_or(U128{});
        if (remainder >= trial) {
            remainder = wrappingSubU128(remainder, trial);
            root = checkedAddU128(shiftRightU128(root, 1), bit).value_or(U128{});
        } else {
            root = shiftRightU128(root, 1);
        }
        bit = shiftRightU128(bit, 2);
    }
    return root.lo;
}

/// @brief `10^exponent` as a 128-bit integer.
/// @param exponent The exponent.
/// @return The power, or empty past 10^38, the largest that fits.
[[nodiscard]] constexpr std::optional<U128> powerOfTenU128(std::uint32_t exponent) noexcept {
    std::optional<U128> power = U128{.hi = 0, .lo = 1};
    for (std::uint32_t digit = 0; digit < exponent && power; ++digit) {
        power = checkedMulU128(*power, U128{.hi = 0, .lo = 10});
    }
    return power;
}

/// @brief Magnitude of a signed 64-bit value as u64; well-defined for INT64_MIN.
[[nodiscard]] constexpr std::uint64_t absU64(std::int64_t value) noexcept {
    return value < 0 ? 0ULL - static_cast<std::uint64_t>(value) : static_cast<std::uint64_t>(value);
}

}  // namespace detail

/// @brief Exact rational number with a runtime decimal-precision tag.
struct Rational {
    /// @brief Signed numerator. Carries the sign of the rational value.
    std::int64_t numerator{0};

    /// @brief Strictly positive denominator. Never zero, never negative.
    std::int64_t denominator{1};

    /// @brief Decimal-precision tag. Invariant: 0 <= value <= kMaxDecimalPlaces.
    DecimalPlaces decimalPlaces{1};

    /// @brief Default-constructs the canonical zero (0/1) at precision 1.
    constexpr Rational() noexcept = default;

    /// @brief Constructs from a whole integer at the given precision.
    /// @param whole            The integer value; stored as `whole/1`.
    /// @param wantedPrecision  Decimal precision; clamped to [0, kMaxDecimalPlaces].
    constexpr Rational(std::int64_t whole, DecimalPlaces wantedPrecision) noexcept
        : numerator{whole}, decimalPlaces{detail::clampDecimalPlaces(wantedPrecision.value)} {}

    /// @brief Constructs from explicit numerator/denominator, then canonicalises.
    ///
    /// A negative @p wantedDenominator flips the sign of @p wantedNumerator,
    /// the pair is reduced by `gcd`, and a denominator of `0` is clamped to
    /// `1`. Use `from` for explicit zero-denominator detection.
    ///
    /// @param wantedNumerator   Signed numerator.
    /// @param wantedDenominator Denominator. May be negative or zero on input.
    /// @param wantedPrecision   Decimal precision; clamped to [0, kMaxDecimalPlaces].
    constexpr Rational(Numerator wantedNumerator, Denominator wantedDenominator,
                       DecimalPlaces wantedPrecision) noexcept
        : numerator{wantedNumerator.value},
          denominator{wantedDenominator.value},
          decimalPlaces{detail::clampDecimalPlaces(wantedPrecision.value)} {
        canonicalise();
    }

    /// @brief Validating factory.
    /// @param wantedNumerator   Signed numerator.
    /// @param wantedDenominator Denominator; `0` is rejected instead of clamped.
    /// @param wantedPrecision   Decimal precision; clamped to [0, kMaxDecimalPlaces].
    /// @return The canonical rational, or `DivisionByZero` if @p wantedDenominator is 0.
    [[nodiscard]] static constexpr std::expected<Rational, RationalError> from(
        Numerator wantedNumerator, Denominator wantedDenominator, DecimalPlaces wantedPrecision) noexcept {
        if (wantedDenominator.value == 0) {
            return std::unexpected(RationalError::DivisionByZero);
        }
        return Rational{wantedNumerator, wantedDenominator, wantedPrecision};
    }

    /// @brief Converts a `double` to a Rational scaled to @p wantedPrecision.
    /// @param value           Source value.
    /// @param wantedPrecision Decimal precision to scale to.
    /// @return A canonical Rational, or an error (NotFinite / Overflow).
    /// @note `noexcept` but not `constexpr` — uses `std::frexp` / `std::isfinite`. Rounds the input's exact binary
    ///       value half away from zero, so the result is the same on every platform: `0.695` to 2 places is
    ///       `69/100`, because the `double` is `0.69499999999999995…`.
    [[nodiscard]] static std::expected<Rational, RationalError> fromFloat(double value,
                                                                          DecimalPlaces wantedPrecision) noexcept;

    /// @brief Converts a `float` to a Rational scaled to @p wantedPrecision.
    /// @param value           Source value.
    /// @param wantedPrecision Decimal precision to scale to.
    /// @return A canonical Rational, or an error (NotFinite / Overflow).
    [[nodiscard]] static std::expected<Rational, RationalError> fromFloat(float value,
                                                                          DecimalPlaces wantedPrecision) noexcept;

    /// @brief Converts a `long double` to a Rational scaled to @p wantedPrecision.
    /// @param value           Source value.
    /// @param wantedPrecision Decimal precision to scale to.
    /// @return A canonical Rational, or an error (NotFinite / Overflow).
    [[nodiscard]] static std::expected<Rational, RationalError> fromFloat(long double value,
                                                                          DecimalPlaces wantedPrecision) noexcept;

    /// @brief Canonical zero (`0/1`) at the given precision.
    /// @param wantedPrecision Decimal precision of the returned value.
    /// @return `0/1` tagged with @p wantedPrecision.
    [[nodiscard]] static constexpr Rational zero(DecimalPlaces wantedPrecision) noexcept {
        return Rational{Numerator{0}, Denominator{1}, wantedPrecision};
    }

    /// @brief Canonical one (`1/1`) at the given precision.
    /// @param wantedPrecision Decimal precision of the returned value.
    /// @return `1/1` tagged with @p wantedPrecision.
    [[nodiscard]] static constexpr Rational one(DecimalPlaces wantedPrecision) noexcept {
        return Rational{Numerator{1}, Denominator{1}, wantedPrecision};
    }

    /// @brief The value's current decimal precision.
    /// @return The `decimalPlaces` tag.
    [[nodiscard]] constexpr DecimalPlaces getDecimalPlaces() const noexcept { return decimalPlaces; }

    /// @brief Whether the value equals `0/1`.
    /// @return `true` if the numerator is zero.
    [[nodiscard]] constexpr bool isZero() const noexcept { return numerator == 0; }

    /// @brief Whether the value is an integer.
    /// @return `true` if the denominator is 1.
    [[nodiscard]] constexpr bool isInteger() const noexcept { return denominator == 1; }

    /// @brief Whether the value is strictly less than zero.
    /// @return `true` if the numerator is negative.
    [[nodiscard]] constexpr bool isNegative() const noexcept { return numerator < 0; }

    /// @brief Converts to `double`, rounded to this value's `decimalPlaces`.
    /// @return The rounded floating-point reading.
    [[nodiscard]] double toDouble() const noexcept { return toDouble(decimalPlaces.value); }

    /// @brief Converts to `double`, rounded to @p requestedDecimalPlaces.
    /// @param requestedDecimalPlaces Number of decimal digits to keep. Values
    ///                               `> 18` fall back to unrounded conversion.
    /// @return The rounded floating-point reading.
    [[nodiscard]] double toDouble(std::uint32_t requestedDecimalPlaces) const noexcept;

    /// @brief Negates. @note Negating a Rational built from `INT64_MIN` overflows.
    /// @return The value with the numerator's sign flipped.
    [[nodiscard]] constexpr Rational operator-() const noexcept {
        return Rational{Numerator{-numerator}, Denominator{denominator}, decimalPlaces};
    }

    /// @brief Multiplicative inverse.
    /// @return `denominator/numerator`, or `unexpected(DivisionByZero)` if zero.
    [[nodiscard]] constexpr std::expected<Rational, RationalError> reciprocal() const noexcept {
        if (numerator == 0) {
            return std::unexpected(RationalError::DivisionByZero);
        }
        if (numerator < 0) {
            return Rational{Numerator{-denominator}, Denominator{-numerator}, decimalPlaces};
        }
        return Rational{Numerator{denominator}, Denominator{numerator}, decimalPlaces};
    }

    /// @brief Three-way comparison. Value-only: ignores `decimalPlaces`.
    ///
    /// Exact for the full int64 range: cross-products are computed in 128
    /// bits, so the ordering is always consistent with `operator==`.
    /// @param other Value to compare against.
    /// @return The ordering of the two exact values.
    [[nodiscard]] constexpr std::strong_ordering operator<=>(const Rational& other) const noexcept {
        auto const leftSign = static_cast<int>(numerator > 0) - static_cast<int>(numerator < 0);
        auto const rightSign = static_cast<int>(other.numerator > 0) - static_cast<int>(other.numerator < 0);
        if (leftSign != rightSign) {
            return leftSign <=> rightSign;
        }
        if (leftSign == 0) {
            return std::strong_ordering::equal;
        }

        auto const leftProduct =
            detail::mulU64(detail::absU64(numerator), static_cast<std::uint64_t>(other.denominator));
        auto const rightProduct =
            detail::mulU64(detail::absU64(other.numerator), static_cast<std::uint64_t>(denominator));
        auto const magnitude = leftProduct <=> rightProduct;
        if (leftSign > 0) {
            return magnitude;
        }
        if (std::is_lt(magnitude)) {
            return std::strong_ordering::greater;
        }
        if (std::is_gt(magnitude)) {
            return std::strong_ordering::less;
        }
        return std::strong_ordering::equal;
    }

    /// @brief Equality. Value-only: ignores `decimalPlaces`.
    /// @param other Value to compare against.
    /// @return `true` when the canonical pairs are identical.
    [[nodiscard]] constexpr bool operator==(const Rational& other) const noexcept {
        return numerator == other.numerator && denominator == other.denominator;
    }

    /// @brief In-place addition. Result precision becomes `max` of the two.
    /// Uses reduce-before-multiply to extend the safe int64 range (Knuth 4.5.1).
    ///
    /// **Saturates rather than overflowing.** If the exact sum -- or any
    /// intermediate cross-term needed to reach it -- is not representable, this
    /// logs at `error` and clamps to the largest magnitude of the correct sign
    /// instead of committing signed-overflow undefined behaviour. See
    /// `saturateToward` for why a defined wrong answer beats UB here.
    /// @param rhs Value to add.
    /// @return `*this`.
    constexpr Rational& operator+=(const Rational& rhs) noexcept {
        if (addWouldOverflow(rhs)) {
            reportOverflow("operator+=", "checkedAdd");
            saturateToward(compareForSaturation(rhs, true), rhs.decimalPlaces);
            return *this;
        }
        addAssignUnchecked(rhs);
        return *this;
    }

    /// @brief In-place subtraction. Result precision becomes `max` of the two.
    ///
    /// Saturates rather than overflowing; see `operator+=`.
    /// @param rhs Value to subtract.
    /// @return `*this`.
    constexpr Rational& operator-=(const Rational& rhs) noexcept {
        if (subWouldOverflow(rhs)) {
            reportOverflow("operator-=", "checkedSub");
            saturateToward(compareForSaturation(rhs, false), rhs.decimalPlaces);
            return *this;
        }
        subAssignUnchecked(rhs);
        return *this;
    }

    /// @brief In-place multiplication. Result precision becomes `max` of the two.
    /// Cross-cancels common factors before multiplying.
    /// @param rhs Value to multiply by.
    /// @return `*this`.
    ///
    /// Saturates rather than overflowing; see `operator+=`.
    constexpr Rational& operator*=(const Rational& rhs) noexcept {
        mulAssignSaturating(rhs, "operator*=", "checkedMul");
        return *this;
    }

    /// @brief Non-throwing division. Result precision becomes `max` of the two.
    ///
    /// **Reports a zero divisor; saturates on overflow.** The `expected` says
    /// *only* whether @p rhs was zero. Division is multiplication by the
    /// divisor's reciprocal, and that product saturates exactly like
    /// `operator*=`: a quotient too large for `int64_t` clamps to
    /// `±INT64_MAX/1`, logs at `error`, and is still returned as a
    /// **successful** `expected`. `INT64_MAX / (1/1000000)` is such a case.
    /// A caller that must not absorb a clamped quotient uses `checkedDiv`,
    /// which routes both failure modes through the one channel.
    /// @param rhs Divisor.
    /// @return `*this / rhs` — possibly saturated — or
    ///         `unexpected(DivisionByZero)` if @p rhs is zero.
    [[nodiscard]] constexpr std::expected<Rational, RationalError> dividedBy(const Rational& rhs) const noexcept {
        auto const divisorReciprocal = rhs.reciprocal();
        if (!divisorReciprocal.has_value()) {
            return std::unexpected(divisorReciprocal.error());
        }
        auto leftCopy = *this;
        // Named for the caller's site, not `operator*=`: the divide is an
        // implementation detail the caller never invoked, and `checkedMul` is
        // not the remedy they can reach for.
        leftCopy.mulAssignSaturating(*divisorReciprocal, "dividedBy", "checkedDiv");
        return leftCopy;
    }

    /// @brief Flat JSON representation used by the Glaze codec below.
    ///
    /// Field names are the wire contract: `{"num":..,"den":..,"dp":..}`.
    struct Wire {
        std::int64_t num{0};  ///< Signed numerator as sent/received.
        std::int64_t den{1};  ///< Denominator as sent/received; may be non-canonical.
        std::uint32_t dp{1};  ///< Decimal-precision tag as sent/received.

        /// @brief Whether these raw values decode without being clamped.
        ///
        /// Names the three clamps `setWire` would otherwise apply silently, so
        /// "was this value altered on the way in?" is answerable *before* the
        /// canonicalising constructor has already hidden the answer. A caller
        /// that has its own decoded `Wire` can ask directly; the wire codec
        /// asks on its behalf, and a `WireClampScope` around the decode acts on it.
        ///
        /// Note that a non-canonical but representable denominator (`4/8`, or
        /// a negative `den`) is *valid*: reducing and sign-normalising it is
        /// canonicalisation, not clamping, and round-trips the same value.
        ///
        /// @return `true` if the values survive decoding unaltered in magnitude.
        [[nodiscard]] constexpr bool validate() const noexcept {
            // `std::in_range` on the magnitude, rather than `!= INT64_MIN`:
            // the actual requirement is that the component can be negated,
            // which is to say its magnitude is representable as int64. That is
            // what canonicalising needs, and it says so directly.
            return den != 0 && dp <= kMaxDecimalPlaces && std::in_range<std::int64_t>(detail::absU64(num)) &&
                   std::in_range<std::int64_t>(detail::absU64(den));
        }
    };

    /// @brief Wire-codec entry (Glaze read side): rebuilds through the
    ///        canonicalising constructor, clamping what it cannot represent.
    ///
    /// `den == 0`, an out-of-range `dp`, or a component whose magnitude does
    /// not fit are clamped rather than rejected, so this never fails — which
    /// means `{"num":5,"den":0,"dp":2}` decodes to a perfectly plausible
    /// `5/1`, and nothing downstream can tell the value was altered.
    ///
    /// Rejecting here would be the wrong layer's call. Whether a clamped value
    /// is a protocol violation or a harmless normalisation depends on where
    /// the bytes came from, and this function cannot know. It records the fact
    /// instead, for a `WireClampScope` around the decode to act on.
    ///
    /// @param wire Raw values decoded from JSON.
    void setWire(Wire wire) noexcept {
        if (!wire.validate()) {
            ++detail::wireClampCounter();
        }
        constexpr auto int64Min = std::numeric_limits<std::int64_t>::min();
        constexpr auto negatableMin = -std::numeric_limits<std::int64_t>::max();
        *this = Rational{Numerator{wire.num == int64Min ? negatableMin : wire.num},
                         Denominator{wire.den == int64Min ? negatableMin : wire.den},
                         DecimalPlaces{detail::clampWireDecimalPlaces(wire.dp)}};
    }

    /// @brief Wire-codec exit (Glaze write side).
    /// @return The canonical members, ready for JSON encoding.
    [[nodiscard]] Wire getWire() const noexcept {
        return Wire{.num = numerator, .den = denominator, .dp = decimalPlaces.value};
    }

private:
    /// @brief Logs an overflow that `operator+=`/`-=`/`*=` saturated instead
    ///        of committing.
    ///
    /// Skipped during constant evaluation: `log` is not `constexpr`, and a
    /// `constexpr` arithmetic expression that saturates should still compile.
    ///
    /// No local `try`/`catch` is needed around the logging call: `morph::log`
    /// is `noexcept` (`docs/spec/core/logger.md`), so an arithmetic operator
    /// cannot start failing because logging failed. This function carried that
    /// workaround until morph#158 moved the guarantee into the logging layer.
    /// The site and the remedy are both supplied by the caller rather than
    /// hardcoded: `dividedBy` saturates *through* `operator*=`'s arithmetic,
    /// and naming that as the site pointed a division caller at a function it
    /// never called, alongside three remedies none of which is a division
    /// (morph#206).
    /// @param where  Which operation saturated, as the caller spells it.
    /// @param remedy The `checked*` helper that reports this case instead.
    static constexpr void reportOverflow(std::string_view where, std::string_view remedy) noexcept {
        if (!std::is_constant_evaluated()) {
            ::morph::log::logError(
                "[Rational] {} overflowed int64 and saturated; the result is clamped, "
                "not exact. Use {} to detect this instead.",
                where, remedy);
        }
    }

    /// @brief `operator*=`'s arithmetic, saturating and logging under a
    ///        caller-chosen site and remedy name.
    ///
    /// Shared by `operator*=` and `dividedBy` so the two cannot drift: one
    /// overflow predicate, one saturation rule, two log attributions.
    /// @param rhs    Value to multiply by.
    /// @param where  Operation name for the overflow log.
    /// @param remedy The `checked*` helper named as the remedy in that log.
    constexpr void mulAssignSaturating(const Rational& rhs, std::string_view where, std::string_view remedy) noexcept {
        if (mulWouldOverflow(rhs)) {
            reportOverflow(where, remedy);
            // Sign of a product is the product of the signs; zero operands
            // cannot overflow, so neither sign is zero here.
            const bool negative = (numerator < 0) != (rhs.numerator < 0);
            saturateToward(negative ? -1 : 1, rhs.decimalPlaces);
            return;
        }
        mulAssignUnchecked(rhs);
    }

    /// @brief Logs an `INT64_MIN` component clamped by `canonicalise`.
    ///
    /// Skipped during constant evaluation, and non-throwing, like
    /// `reportOverflow` -- see that function for why no local try/catch is
    /// needed (morph#158 moved that guarantee into the logging layer).
    static constexpr void reportClamp() noexcept {
        if (!std::is_constant_evaluated()) {
            ::morph::log::logError(
                "[Rational] an INT64_MIN component was clamped to -INT64_MAX; "
                "canonicalising it would require negating a value with no positive "
                "counterpart.");
        }
    }

    /// @brief The sign the saturated result should carry, for `+=` / `-=`.
    ///
    /// Determined by exact comparison rather than by computing the true sum,
    /// which by definition does not fit. `a + b` has the sign of `a` versus
    /// `-b`; `a - b` has the sign of `a` versus `b`. Both use the type's own
    /// exact 128-bit-wide comparison, so a mixed-sign case whose cross-terms
    /// overflow still saturates in the mathematically correct direction.
    /// @param rhs      The other operand.
    /// @param addition `true` for `+=`, `false` for `-=`.
    /// @return `-1`, `0` or `1`.
    [[nodiscard]] constexpr int compareForSaturation(const Rational& rhs, bool addition) const noexcept {
        const auto ordering = addition ? (*this <=> -rhs) : (*this <=> rhs);
        // std::is_lt/is_gt, not `ordering < 0`: comparing an ordering against
        // the literal 0 trips -Wzero-as-null-pointer-constant under
        // -Weverything, which this repository builds with.
        if (std::is_lt(ordering)) {
            return -1;
        }
        return std::is_gt(ordering) ? 1 : 0;
    }

    /// @brief Clamps this value to the largest representable magnitude with
    ///        sign @p sign, at `max(decimalPlaces, other)`.
    ///
    /// Saturation, not an exception and not UB. `operator+` and friends are
    /// used inside strand-bound model code and in `constexpr` expressions;
    /// throwing would change their contract for every existing caller, while
    /// leaving the overflow undefined is what this whole change exists to
    /// stop. A clamped value is wrong, but it is *defined* wrong, it is
    /// logged, and `checkedAdd`/`checkedSub`/`checkedMul`/`checkedDiv` remain
    /// available for callers that need to detect the condition rather than
    /// absorb it.
    /// @param sign  Direction to clamp toward; `0` yields zero.
    /// @param other The other operand's precision, folded in as usual.
    constexpr void saturateToward(int sign, DecimalPlaces other) noexcept {
        constexpr auto maxValue = std::numeric_limits<std::int64_t>::max();
        numerator = sign == 0 ? 0 : (sign < 0 ? -maxValue : maxValue);
        denominator = 1;
        widenPrecisionTo(other);
    }

    /// @brief The factors that scale `*this` and @p rhs's numerators (and
    ///        `*this`'s denominator) to their least common denominator.
    struct DenominatorScale {
        std::int64_t leftScaled;
        std::int64_t rightScaled;
    };

    /// @brief Computes the scale factors for `a/b op c/d == (a*d' op c*b')/(b*d')`,
    ///        where `b' = b/gcd(b,d)`, `d' = d/gcd(b,d)`.
    ///
    /// The reduced cross-multiplication both `+=`/`-=`'s arithmetic and their
    /// overflow checks need identically. Returns the bare factors rather than
    /// the scaled numerators themselves: `addWouldOverflow`/`subWouldOverflow`
    /// must run `detail::mulOverflows` on `numerator * rightScaled` *before*
    /// forming that product, so a helper that returns the already-multiplied
    /// values would have to compute the very product being checked for.
    /// @param rhs The other operand.
    /// @return `rightScaled` multiplies `this->numerator` and
    ///         `this->denominator`; `leftScaled` multiplies `rhs.numerator`
    ///         (see `addAssignUnchecked`, which applies them).
    [[nodiscard]] constexpr DenominatorScale scaleFactorsFor(const Rational& rhs) const noexcept {
        auto const denominatorGcd = std::gcd(denominator, rhs.denominator);
        return DenominatorScale{
            .leftScaled = denominator / denominatorGcd,
            .rightScaled = rhs.denominator / denominatorGcd,
        };
    }

    /// @brief `operator+=`'s arithmetic, without the overflow check.
    /// @param rhs Value to add.
    constexpr void addAssignUnchecked(const Rational& rhs) noexcept {
        auto const scale = scaleFactorsFor(rhs);
        numerator = (numerator * scale.rightScaled) + (rhs.numerator * scale.leftScaled);
        denominator = denominator * scale.rightScaled;
        widenPrecisionTo(rhs.decimalPlaces);
        canonicalise();
    }

    /// @brief `operator-=`'s arithmetic, without the overflow check.
    /// @param rhs Value to subtract.
    constexpr void subAssignUnchecked(const Rational& rhs) noexcept {
        auto const scale = scaleFactorsFor(rhs);
        numerator = (numerator * scale.rightScaled) - (rhs.numerator * scale.leftScaled);
        denominator = denominator * scale.rightScaled;
        widenPrecisionTo(rhs.decimalPlaces);
        canonicalise();
    }

    /// @brief `operator*=`'s arithmetic, without the overflow check.
    /// @param rhs Value to multiply by.
    constexpr void mulAssignUnchecked(const Rational& rhs) noexcept {
        auto const absoluteLeftNumerator = numerator < 0 ? -numerator : numerator;
        auto const absoluteRightNumerator = rhs.numerator < 0 ? -rhs.numerator : rhs.numerator;
        auto const crossDivisorOne = std::gcd(absoluteLeftNumerator, rhs.denominator);
        auto const crossDivisorTwo = std::gcd(absoluteRightNumerator, denominator);
        auto const reducedLeftNumerator = numerator / crossDivisorOne;
        auto const reducedRightNumerator = rhs.numerator / crossDivisorTwo;
        auto const reducedLeftDenominator = denominator / crossDivisorTwo;
        auto const reducedRightDenominator = rhs.denominator / crossDivisorOne;
        numerator = reducedLeftNumerator * reducedRightNumerator;
        denominator = reducedLeftDenominator * reducedRightDenominator;
        widenPrecisionTo(rhs.decimalPlaces);
        canonicalise();
    }

public:
    /// @brief Applies `+=`'s arithmetic, having already proven it cannot overflow.
    ///
    /// For `checkedAdd`, which has just run `addWouldOverflow` and must not
    /// re-enter `operator+=`'s saturating path. Calling this without that
    /// check is undefined on overflow -- the check is the precondition.
    /// @param rhs Value to add.
    /// @return `false`, with `*this` unchanged, when the exact numerator is
    ///         `INT64_MIN`, which the canonical form clamps and so cannot hold
    ///         exactly.
    [[nodiscard]] constexpr bool addAssignChecked(const Rational& rhs) noexcept {
        auto const scale = scaleFactorsFor(rhs);
        if ((numerator * scale.rightScaled) + (rhs.numerator * scale.leftScaled) ==
            std::numeric_limits<std::int64_t>::min()) {
            return false;
        }
        addAssignUnchecked(rhs);
        return true;
    }

    /// @brief Applies `-=`'s arithmetic, having already proven it cannot overflow.
    /// @param rhs Value to subtract.
    /// @return `false`, with `*this` unchanged, when the exact numerator is `INT64_MIN`.
    [[nodiscard]] constexpr bool subAssignChecked(const Rational& rhs) noexcept {
        auto const scale = scaleFactorsFor(rhs);
        if ((numerator * scale.rightScaled) - (rhs.numerator * scale.leftScaled) ==
            std::numeric_limits<std::int64_t>::min()) {
            return false;
        }
        subAssignUnchecked(rhs);
        return true;
    }

    /// @brief Applies `*=`'s arithmetic, having already proven it cannot overflow.
    /// @param rhs Value to multiply by.
    /// @return `false`, with `*this` unchanged, when the exact numerator is `INT64_MIN`.
    [[nodiscard]] constexpr bool mulAssignChecked(const Rational& rhs) noexcept {
        auto const absoluteLeftNumerator = numerator < 0 ? -numerator : numerator;
        auto const absoluteRightNumerator = rhs.numerator < 0 ? -rhs.numerator : rhs.numerator;
        auto const crossDivisorOne = std::gcd(absoluteLeftNumerator, rhs.denominator);
        auto const crossDivisorTwo = std::gcd(absoluteRightNumerator, denominator);
        if (crossDivisorOne != 0 && crossDivisorTwo != 0 &&
            (numerator / crossDivisorOne) * (rhs.numerator / crossDivisorTwo) ==
                std::numeric_limits<std::int64_t>::min()) {
            return false;
        }
        mulAssignUnchecked(rhs);
        return true;
    }

    /// @brief Whether `*this + rhs` would overflow any intermediate or the result.
    /// @param rhs The addend.
    /// @return `true` if the addition cannot be performed exactly.
    [[nodiscard]] constexpr bool addWouldOverflow(const Rational& rhs) const noexcept {
        auto const scale = scaleFactorsFor(rhs);
        if (detail::mulOverflows(numerator, scale.rightScaled) ||
            detail::mulOverflows(rhs.numerator, scale.leftScaled) ||
            detail::mulOverflows(denominator, scale.rightScaled)) {
            return true;
        }
        return detail::addOverflows(numerator * scale.rightScaled, rhs.numerator * scale.leftScaled);
    }

    /// @brief Whether `*this - rhs` would overflow any intermediate or the result.
    /// @param rhs The subtrahend.
    /// @return `true` if the subtraction cannot be performed exactly.
    [[nodiscard]] constexpr bool subWouldOverflow(const Rational& rhs) const noexcept {
        auto const scale = scaleFactorsFor(rhs);
        if (detail::mulOverflows(numerator, scale.rightScaled) ||
            detail::mulOverflows(rhs.numerator, scale.leftScaled) ||
            detail::mulOverflows(denominator, scale.rightScaled)) {
            return true;
        }
        return detail::subOverflows(numerator * scale.rightScaled, rhs.numerator * scale.leftScaled);
    }

    /// @brief Whether `*this * rhs` would overflow, after cross-cancelling.
    ///
    /// Checks the cross-cancelled factors `operator*=` actually multiplies:
    /// cross-cancelling is what keeps most products in range, so checking the
    /// raw operands would reject pairs that multiply perfectly well.
    /// @param rhs The factor.
    /// @return `true` if the product cannot be represented.
    [[nodiscard]] constexpr bool mulWouldOverflow(const Rational& rhs) const noexcept {
        auto const absoluteLeftNumerator = numerator < 0 ? -numerator : numerator;
        auto const absoluteRightNumerator = rhs.numerator < 0 ? -rhs.numerator : rhs.numerator;
        auto const crossDivisorOne = std::gcd(absoluteLeftNumerator, rhs.denominator);
        auto const crossDivisorTwo = std::gcd(absoluteRightNumerator, denominator);
        if (crossDivisorOne == 0 || crossDivisorTwo == 0) {
            return false;  // a zero numerator: the product is zero
        }
        return detail::mulOverflows(numerator / crossDivisorOne, rhs.numerator / crossDivisorTwo) ||
               detail::mulOverflows(denominator / crossDivisorTwo, rhs.denominator / crossDivisorOne);
    }

private:
    /// @brief Restores the canonical-form invariants in place (denominator > 0,
    ///        gcd reduced, zero denominator clamped to 1). Leaves `decimalPlaces`
    ///        untouched (it is not a value property).
    constexpr void canonicalise() noexcept {
        if (denominator == 0) {
            denominator = 1;
            return;
        }
        constexpr auto minValue = std::numeric_limits<std::int64_t>::min();
        constexpr auto maxValue = std::numeric_limits<std::int64_t>::max();

        // Neither component may be INT64_MIN past this point: canonicalising
        // needs `|value|` and a sign flip, and `-INT64_MIN` is not
        // representable -- negating it is undefined behaviour. INT64_MIN is
        // reachable two ways: constructing a Rational with such a numerator
        // directly, and *ordinary arithmetic* landing on it exactly
        // (`-INT64_MAX - 1` is a perfectly legal subtraction whose result is
        // INT64_MIN).
        //
        // Clamped to the adjacent representable magnitude, matching what
        // `setWire` does for the same values arriving off the wire. The value
        // is off by one ulp; it is not undefined.
        if (numerator == minValue || denominator == minValue) {
            reportClamp();
            numerator = numerator == minValue ? -maxValue : numerator;
            denominator = denominator == minValue ? -maxValue : denominator;
        }

        // Flips the sign via unsigned subtraction from zero rather than
        // signed negation: both components are already clamped off
        // INT64_MIN above, so `-numerator`/`-denominator` would be
        // well-defined here, but it is exactly the negate-under-sign-check
        // shape GCC's `-Wstrict-overflow` flags once this function is
        // inlined at `-O3`.
        if (denominator < 0) {
            numerator = static_cast<std::int64_t>(0ULL - static_cast<std::uint64_t>(numerator));
            denominator = static_cast<std::int64_t>(0ULL - static_cast<std::uint64_t>(denominator));
        }
        // Magnitudes via `absU64`, so the gcd never negates either component.
        // The result cannot exceed INT64_MAX: gcd(a, b) <= min(a, b) and the
        // denominator is at most INT64_MAX here.
        auto const divisor =
            static_cast<std::int64_t>(std::gcd(detail::absU64(numerator), detail::absU64(denominator)));
        if (divisor > 1) {
            numerator /= divisor;
            denominator /= divisor;
        }
    }

    /// @brief Sets `decimalPlaces` to `max(this, other)`.
    constexpr void widenPrecisionTo(DecimalPlaces other) noexcept {
        if (other.value > decimalPlaces.value) {
            decimalPlaces = other;
        }
    }
};

// Sanity checks: trivially copyable and standard layout.
static_assert(std::is_trivially_copyable_v<Rational>);
static_assert(std::is_standard_layout_v<Rational>);

// ---------------------------------------------------------------------------
// Free-function rounding helpers (live next to Rational so ADL finds them).
// ---------------------------------------------------------------------------

/// @brief Absolute value of a rational. Precision is preserved.
/// @param value Value to take the absolute value of.
/// @return The non-negative value with the same magnitude.
[[nodiscard]] constexpr Rational abs(const Rational& value) noexcept {
    return value.numerator < 0
               ? Rational{Numerator{-value.numerator}, Denominator{value.denominator}, value.decimalPlaces}
               : value;
}

/// @brief Rounds toward positive infinity.
/// @param value Value to round.
/// @return The smallest integer `>= value`.
[[nodiscard]] constexpr std::int64_t ceil(const Rational& value) noexcept {
    auto const quotient = value.numerator / value.denominator;
    auto const remainder = value.numerator % value.denominator;
    if (remainder != 0 && value.numerator > 0) {
        return quotient + 1;
    }
    return quotient;
}

/// @brief Rounds toward negative infinity.
/// @param value Value to round.
/// @return The largest integer `<= value`.
[[nodiscard]] constexpr std::int64_t floor(const Rational& value) noexcept {
    auto const quotient = value.numerator / value.denominator;
    auto const remainder = value.numerator % value.denominator;
    if (remainder != 0 && value.numerator < 0) {
        return quotient - 1;
    }
    return quotient;
}

/// @brief Truncates toward zero.
/// @param value Value to truncate.
/// @return The integer part of the value.
[[nodiscard]] constexpr std::int64_t trunc(const Rational& value) noexcept {
    return value.numerator / value.denominator;
}

/// @brief Rounds to a fixed number of decimal places **exactly, without leaving
///        the `Rational` domain** -- the operation `ceil`/`floor`/`trunc` do not
///        offer, since those return `std::int64_t` and so only ever round to
///        zero decimal places.
///
/// This changes the **value**, not merely the `decimalPlaces` tag: the result is
/// the multiple of `10^-places` nearest @p value, ties resolved by @p mode, and
/// it is tagged at @p places so display and storage agree digit for digit. A
/// value already representable at @p places decimals is returned unchanged
/// except for that tag, so the common case is exact and cannot overflow.
///
/// **Saturates rather than overflowing**, like every other `Rational`
/// arithmetic path: rounding scales by `10^places`, so a value whose scaled form
/// exceeds `int64` range clamps to `+/-INT64_MAX` and logs at `error` (see
/// `operator*=`). A caller who must not show a clamped value rounds with
/// `checkedRoundToDecimalPlaces`, which computes the scale-up in 128 bits and
/// reports a result that does not fit.
///
/// @param value  Value to round.
/// @param places Target decimal places; silently clamped to `[0, kMaxDecimalPlaces]`.
/// @param mode   Tie-breaking rule. Defaults to half away from zero, matching
///               morph's display path.
/// @return The rounded value, tagged at @p places.
[[nodiscard]] constexpr Rational roundToDecimalPlaces(const Rational& value, DecimalPlaces places,
                                                      RoundingMode mode = RoundingMode::HalfAwayFromZero) noexcept;

// ---------------------------------------------------------------------------
// Plain Rational arithmetic (max-precision propagation).
// ---------------------------------------------------------------------------

/// @brief Adds two Rationals. Result precision is `max` of the two.
/// @param lhs Left operand.
/// @param rhs Right operand.
/// @return The exact sum.
[[nodiscard]] constexpr Rational operator+(const Rational& lhs, const Rational& rhs) noexcept {
    auto result = lhs;
    result += rhs;
    return result;
}

/// @brief Subtracts two Rationals. Result precision is `max` of the two.
/// @param lhs Left operand.
/// @param rhs Right operand.
/// @return The exact difference.
[[nodiscard]] constexpr Rational operator-(const Rational& lhs, const Rational& rhs) noexcept {
    auto result = lhs;
    result -= rhs;
    return result;
}

/// @brief Multiplies two Rationals. Result precision is `max` of the two.
/// @param lhs Left operand.
/// @param rhs Right operand.
/// @return The exact product.
[[nodiscard]] constexpr Rational operator*(const Rational& lhs, const Rational& rhs) noexcept {
    auto result = lhs;
    result *= rhs;
    return result;
}

/// @brief Divides two Rationals. Result precision is `max` of the two.
///
/// Saturates on overflow and still reports success; see `Rational::dividedBy`,
/// and `checkedDiv` for the exact-or-nothing form.
/// @param lhs Dividend.
/// @param rhs Divisor.
/// @return `lhs / rhs` — possibly saturated — or `unexpected(DivisionByZero)`
///         if @p rhs is zero.
[[nodiscard]] constexpr std::expected<Rational, RationalError> operator/(const Rational& lhs,
                                                                         const Rational& rhs) noexcept {
    return lhs.dividedBy(rhs);
}

/// @brief Adds two Rationals, reporting overflow instead of saturating.
///
/// `operator+` saturates and logs when the exact sum does not fit, so it is
/// never undefined -- but it is also silently inexact. This returns the
/// overflow instead, for callers that must not absorb it: a ledger totalling
/// rows needs to *stop*, not to carry on with a clamped balance.
///
/// Every intermediate is checked before any is formed, since detecting signed
/// overflow by performing it is itself undefined. Note the cross-terms are the
/// tighter bound: they can overflow while the final result would have been
/// perfectly representable, which is exactly the case a caller cannot spot by
/// inspecting the answer.
///
/// An exact numerator of `INT64_MIN` is an overflow too, in every checked form:
/// the canonical form clamps it one ulp toward zero, so it cannot be held exactly.
///
/// @param lhs Left addend.
/// @param rhs Right addend.
/// @return The exact sum, or `unexpected(RationalError::Overflow)`.
[[nodiscard]] constexpr std::expected<Rational, RationalError> checkedAdd(const Rational& lhs,
                                                                          const Rational& rhs) noexcept {
    if (lhs.addWouldOverflow(rhs)) {
        return std::unexpected(RationalError::Overflow);
    }
    auto result = lhs;
    if (!result.addAssignChecked(rhs)) {
        return std::unexpected(RationalError::Overflow);
    }
    return result;
}

/// @brief Subtracts two Rationals, reporting overflow instead of saturating.
///
/// The `checkedAdd` counterpart; see that function.
/// @param lhs Minuend.
/// @param rhs Subtrahend.
/// @return The exact difference, or `unexpected(RationalError::Overflow)`.
[[nodiscard]] constexpr std::expected<Rational, RationalError> checkedSub(const Rational& lhs,
                                                                          const Rational& rhs) noexcept {
    if (lhs.subWouldOverflow(rhs)) {
        return std::unexpected(RationalError::Overflow);
    }
    auto result = lhs;
    if (!result.subAssignChecked(rhs)) {
        return std::unexpected(RationalError::Overflow);
    }
    return result;
}

/// @brief Multiplies two Rationals, reporting overflow instead of saturating.
///
/// Checks the cross-cancelled factors `operator*` actually multiplies, not the
/// raw operands -- see `Rational::mulWouldOverflow`.
/// @param lhs Left factor.
/// @param rhs Right factor.
/// @return The exact product, or `unexpected(RationalError::Overflow)`.
[[nodiscard]] constexpr std::expected<Rational, RationalError> checkedMul(const Rational& lhs,
                                                                          const Rational& rhs) noexcept {
    if (lhs.mulWouldOverflow(rhs)) {
        return std::unexpected(RationalError::Overflow);
    }
    auto result = lhs;
    if (!result.mulAssignChecked(rhs)) {
        return std::unexpected(RationalError::Overflow);
    }
    return result;
}

/// @brief Divides two Rationals, reporting overflow instead of saturating.
///
/// The escape hatch division was missing (morph#206). `dividedBy` and
/// `operator/` already return `std::expected`, but they spend it on the zero
/// divisor alone: an overflowing quotient saturates and comes back as a
/// *successful* `expected` holding a clamp, so a caller doing the right thing
/// and checking the result is told the division succeeded. This reports both
/// failure modes through the one channel.
///
/// Division is multiplication by the divisor's reciprocal, so this is exactly
/// `checkedMul` against `rhs.reciprocal()` — the same operand pair
/// `dividedBy` forms internally, checked by the same `mulWouldOverflow`
/// predicate the operator uses. The operators and the checked forms therefore
/// cannot disagree about which quotients fit.
///
/// @param lhs Dividend.
/// @param rhs Divisor.
/// @return The exact quotient; `unexpected(RationalError::DivisionByZero)` if
///         @p rhs is zero; `unexpected(RationalError::Overflow)` if the
///         quotient is not representable.
[[nodiscard]] constexpr std::expected<Rational, RationalError> checkedDiv(const Rational& lhs,
                                                                          const Rational& rhs) noexcept {
    auto const divisorReciprocal = rhs.reciprocal();
    if (!divisorReciprocal.has_value()) {
        return std::unexpected(divisorReciprocal.error());
    }
    return checkedMul(lhs, *divisorReciprocal);
}

// ---------------------------------------------------------------------------
// Mixed-type arithmetic with automatic expected-propagation.
// ---------------------------------------------------------------------------

namespace detail {

using ExpectedRational = std::expected<Rational, RationalError>;

/// @brief Concept: matches `Rational` (after cvref-stripping).
template <typename T>
concept IsRational = std::same_as<std::remove_cvref_t<T>, Rational>;

/// @brief Concept: matches `std::expected<Rational, RationalError>`.
template <typename T>
concept IsExpectedRational = std::same_as<std::remove_cvref_t<T>, ExpectedRational>;

/// @brief Concept: matches any standard floating-point type.
template <typename T>
concept IsFloat = std::floating_point<std::remove_cvref_t<T>>;

/// @brief Concept: a Rational-family operand (Rational or ExpectedRational).
template <typename T>
concept RationalLike = IsRational<T> || IsExpectedRational<T>;

/// @brief Concept: an operand the mixed-type overload accepts.
template <typename T>
concept LiftableOperand = RationalLike<T> || IsFloat<T>;

/// @brief Concept: an operand whose presence forces the mixed-type overload to fire.
template <typename T>
concept NeedsLifting = IsExpectedRational<T> || IsFloat<T>;

/// @brief Lifts a `Rational` to `ExpectedRational` (always succeeds).
[[nodiscard]] constexpr ExpectedRational lift(const Rational& value, DecimalPlaces /*wantedPrecision*/) noexcept {
    return ExpectedRational{value};
}

/// @brief Forwards an `ExpectedRational` unchanged.
[[nodiscard]] constexpr ExpectedRational lift(const ExpectedRational& value,
                                              DecimalPlaces /*wantedPrecision*/) noexcept {
    return value;
}

/// @brief Lifts a floating-point value via `Rational::fromFloat` at @p fallback precision.
template <std::floating_point Float>
[[nodiscard]] inline ExpectedRational lift(Float value, DecimalPlaces fallback) noexcept {
    return Rational::fromFloat(value, fallback);
}

/// @brief The precision to lift a float operand to: the Rational-family
///        operand's precision. Picks whichever side carries one (at least one
///        always does).
template <typename Left, typename Right>
[[nodiscard]] constexpr DecimalPlaces liftPrecision(const Left& lhs, const Right& rhs) noexcept {
    if constexpr (IsRational<Left>) {
        return lhs.decimalPlaces;
    } else if constexpr (IsExpectedRational<Left>) {
        return lhs ? lhs->decimalPlaces : DecimalPlaces{1};
    } else if constexpr (IsRational<Right>) {
        return rhs.decimalPlaces;
    } else if constexpr (IsExpectedRational<Right>) {
        return rhs ? rhs->decimalPlaces : DecimalPlaces{1};
    } else {
        return DecimalPlaces{1};
    }
}

/// @brief Lifts both mixed-type operands to `Rational`, at their shared precision.
///
/// Shared by the free `+`/`-`/`*`/`/` operators below: each lifts `lhs` then
/// `rhs` to `liftPrecision(lhs, rhs)`, propagating the first error encountered
/// left to right, and differs only in which operator it applies to the two
/// lifted values afterward.
/// @param lhs Left operand (Rational, expected-Rational, or floating point).
/// @param rhs Right operand (Rational, expected-Rational, or floating point).
/// @return Both operands as `Rational`, or the first error encountered left to right.
template <typename Left, typename Right>
[[nodiscard]] inline std::expected<std::pair<Rational, Rational>, RationalError> liftBoth(const Left& lhs,
                                                                                          const Right& rhs) noexcept {
    auto const precision = liftPrecision(lhs, rhs);
    auto const leftExpected = lift(lhs, precision);
    if (!leftExpected) {
        return std::unexpected(leftExpected.error());
    }
    auto const rightExpected = lift(rhs, precision);
    if (!rightExpected) {
        return std::unexpected(rightExpected.error());
    }
    return std::pair<Rational, Rational>{*leftExpected, *rightExpected};
}

}  // namespace detail

/// @brief Mixed-type addition with automatic expected-propagation.
/// @param lhs Left operand (Rational, expected-Rational, or floating point).
/// @param rhs Right operand (Rational, expected-Rational, or floating point).
/// @return The exact sum, or the first error encountered left to right.
template <typename Left, typename Right>
    requires(detail::RationalLike<Left> || detail::RationalLike<Right>) &&
            (detail::NeedsLifting<Left> || detail::NeedsLifting<Right>) &&
            (detail::LiftableOperand<Left> && detail::LiftableOperand<Right>)
[[nodiscard]] inline detail::ExpectedRational operator+(const Left& lhs, const Right& rhs) noexcept {
    auto const lifted = detail::liftBoth(lhs, rhs);
    if (!lifted) {
        return std::unexpected(lifted.error());
    }
    return lifted->first + lifted->second;
}

/// @brief Mixed-type subtraction with automatic expected-propagation.
/// @param lhs Left operand (Rational, expected-Rational, or floating point).
/// @param rhs Right operand (Rational, expected-Rational, or floating point).
/// @return The exact difference, or the first error encountered left to right.
template <typename Left, typename Right>
    requires(detail::RationalLike<Left> || detail::RationalLike<Right>) &&
            (detail::NeedsLifting<Left> || detail::NeedsLifting<Right>) &&
            (detail::LiftableOperand<Left> && detail::LiftableOperand<Right>)
[[nodiscard]] inline detail::ExpectedRational operator-(const Left& lhs, const Right& rhs) noexcept {
    auto const lifted = detail::liftBoth(lhs, rhs);
    if (!lifted) {
        return std::unexpected(lifted.error());
    }
    return lifted->first - lifted->second;
}

/// @brief Mixed-type multiplication with automatic expected-propagation.
/// @param lhs Left operand (Rational, expected-Rational, or floating point).
/// @param rhs Right operand (Rational, expected-Rational, or floating point).
/// @return The exact product, or the first error encountered left to right.
template <typename Left, typename Right>
    requires(detail::RationalLike<Left> || detail::RationalLike<Right>) &&
            (detail::NeedsLifting<Left> || detail::NeedsLifting<Right>) &&
            (detail::LiftableOperand<Left> && detail::LiftableOperand<Right>)
[[nodiscard]] inline detail::ExpectedRational operator*(const Left& lhs, const Right& rhs) noexcept {
    auto const lifted = detail::liftBoth(lhs, rhs);
    if (!lifted) {
        return std::unexpected(lifted.error());
    }
    return lifted->first * lifted->second;
}

/// @brief Mixed-type division with automatic expected-propagation.
/// @param lhs Dividend (Rational, expected-Rational, or floating point).
/// @param rhs Divisor (Rational, expected-Rational, or floating point).
/// @return The exact quotient, or the first error encountered left to right.
template <typename Left, typename Right>
    requires(detail::RationalLike<Left> || detail::RationalLike<Right>) &&
            (detail::NeedsLifting<Left> || detail::NeedsLifting<Right>) &&
            (detail::LiftableOperand<Left> && detail::LiftableOperand<Right>)
[[nodiscard]] inline detail::ExpectedRational operator/(const Left& lhs, const Right& rhs) noexcept {
    auto const lifted = detail::liftBoth(lhs, rhs);
    if (!lifted) {
        return std::unexpected(lifted.error());
    }
    return lifted->first / lifted->second;
}

// ---------------------------------------------------------------------------
// fromFloat and toDouble out-of-class implementations.
// ---------------------------------------------------------------------------

namespace detail {

/// @brief Computes `10^decimalPlaces` as `std::int64_t`. Returns `0` on overflow.
[[nodiscard]] constexpr std::int64_t powerOfTen(std::uint32_t decimalPlaces) noexcept {
    if (decimalPlaces > 18) {
        return 0;
    }
    auto result = std::int64_t{1};
    for (std::uint32_t digit = 0; digit < decimalPlaces; ++digit) {
        result *= 10;
    }
    return result;
}

/// @brief A 192-bit unsigned integer as three 64-bit limbs, least significant first.
using U192 = std::array<std::uint64_t, 3>;

/// @brief The number of significant bits of @p value.
/// @param value The integer.
/// @return The index of its highest set bit plus one; `0` for zero.
[[nodiscard]] constexpr std::uint32_t bitWidthU192(const U192& value) noexcept {
    for (std::size_t limb = value.size(); limb > 0; --limb) {
        if (value.at(limb - 1) != 0) {
            return static_cast<std::uint32_t>(((limb - 1) * 64U) +
                                              static_cast<std::size_t>(std::bit_width(value.at(limb - 1))));
        }
    }
    return 0;
}

/// @brief One bit of @p value.
/// @param value The integer.
/// @param index The bit, counted from the least significant.
/// @return Whether it is set; `false` past the top.
[[nodiscard]] constexpr bool bitU192(const U192& value, std::uint32_t index) noexcept {
    return index < 192U && ((value.at(index / 64U) >> (index % 64U)) & 1U) != 0;
}

/// @brief The 64 bits of @p value from bit @p from up.
/// @param value The integer.
/// @param from  The lowest bit taken.
/// @return `(value >> from) mod 2^64`.
[[nodiscard]] constexpr std::uint64_t bitsFromU192(const U192& value, std::uint32_t from) noexcept {
    if (from >= 192U) {
        return 0;
    }
    std::uint32_t const limb = from / 64U;
    std::uint32_t const offset = from % 64U;
    std::uint64_t bits = value.at(limb) >> offset;
    if (offset != 0 && limb + 1 < value.size()) {
        bits |= value.at(limb + 1) << (64U - offset);
    }
    return bits;
}

/// @brief A finite floating-point magnitude as an integer significand times a power of two, exactly.
struct BinaryMagnitude {
    /// @brief The significand: below `2^digits` of the floating-point type.
    U128 significand;
    /// @brief The power of two it is multiplied by.
    int exponent = 0;
};

/// @brief Splits `|value|` into `significand * 2^exponent` with no rounding.
/// @tparam Float A binary floating-point type with at most 128 significand bits.
/// @param value A finite value.
/// @return The significand and exponent.
template <std::floating_point Float>
[[nodiscard]] inline BinaryMagnitude decomposeFinite(Float value) noexcept {
    static_assert(std::numeric_limits<Float>::radix == 2);
    static_assert(std::numeric_limits<Float>::digits <= 128);
    constexpr int digits = std::numeric_limits<Float>::digits;
    int exponent = 0;
    // `fraction` is in [0.5, 1), or zero, so scaling it by 2^digits gives an integer below 2^digits, exactly.
    Float const fraction = std::frexp(std::fabs(value), &exponent);
    Float const whole = std::ldexp(fraction, digits);
    Float const high = std::floor(std::ldexp(whole, -64));
    Float const low = whole - std::ldexp(high, 64);
    return BinaryMagnitude{
        .significand = U128{.hi = static_cast<std::uint64_t>(high), .lo = static_cast<std::uint64_t>(low)},
        .exponent = exponent - digits};
}

/// @brief Shared implementation of the three `Rational::fromFloat` overloads.
///
/// `|value| * 10^p` is `significand * 5^p * 2^(exponent + p)` exactly. The product of the first two fits 192 bits
/// (a significand below 2^128 times `5^18` below 2^42), and the power of two is a shift. Half away from zero rounds
/// up exactly when the first discarded bit is set, so no other discarded bit is looked at.
template <std::floating_point Float>
[[nodiscard]] inline ExpectedRational fromFloatImpl(Float value, DecimalPlaces wantedPrecision) noexcept {
    if (!std::isfinite(value)) {
        return std::unexpected(RationalError::NotFinite);
    }

    auto const rawPrecision = clampDecimalPlaces(wantedPrecision.value);
    // rawPrecision is clamped to <= kMaxDecimalPlaces, so powerOfTen cannot
    // return its overflow sentinel here.
    auto const scale = powerOfTen(rawPrecision);
    std::uint64_t fivePower = 1;
    for (std::uint32_t place = 0; place < rawPrecision; ++place) {
        fivePower *= 5U;
    }

    BinaryMagnitude const binary = decomposeFinite(value);
    U128 const lowProduct = mulU64(binary.significand.lo, fivePower);
    U128 const highProduct = mulU64(binary.significand.hi, fivePower);
    std::uint64_t const middle = lowProduct.hi + highProduct.lo;
    std::uint64_t const carry = middle < lowProduct.hi ? 1U : 0U;
    U192 const product{lowProduct.lo, middle, highProduct.hi + carry};

    bool const negative = std::signbit(value);
    constexpr auto maxPositive = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    // INT64_MIN is accepted for a negative value; the constructor below clamps it, as canonicalise() does everywhere.
    std::uint64_t const limit = negative ? maxPositive + 1U : maxPositive;
    auto const width = static_cast<int>(bitWidthU192(product));
    int const shift = binary.exponent + static_cast<int>(rawPrecision);

    // The integer part keeps `width + shift` bits; more than 64 cannot fit.
    if (width != 0 && width + shift > 64) {
        return std::unexpected(RationalError::Overflow);
    }
    std::uint64_t magnitude = 0;
    if (width != 0 && shift >= 0) {
        magnitude = product.front() << static_cast<std::uint32_t>(shift);
    } else if (width != 0) {
        auto const dropped = static_cast<std::uint32_t>(-shift);
        magnitude = bitsFromU192(product, dropped);
        if (bitU192(product, dropped - 1U)) {
            if (magnitude >= limit) {
                return std::unexpected(RationalError::Overflow);
            }
            ++magnitude;
        }
    }
    if (magnitude > limit) {
        return std::unexpected(RationalError::Overflow);
    }
    // Negated in unsigned arithmetic, then converted: well defined for every magnitude up to 2^63.
    auto const scaledNumerator = static_cast<std::int64_t>(negative ? std::uint64_t{0} - magnitude : magnitude);
    return Rational{Numerator{scaledNumerator}, Denominator{scale}, DecimalPlaces{rawPrecision}};
}

}  // namespace detail

constexpr Rational roundToDecimalPlaces(const Rational& value, DecimalPlaces places, RoundingMode mode) noexcept {
    auto const wanted = detail::clampWireDecimalPlaces(places.value);
    // `wanted <= kMaxDecimalPlaces` after the clamp, so this never returns the
    // overflow sentinel and `scale >= 1`.
    auto const scale = detail::powerOfTen(wanted);

    // Fast, exact, overflow-free path: `value * 10^wanted` is an integer exactly
    // when the canonical denominator divides `10^wanted`. Nothing to round --
    // only the tag moves. This also covers every integer-valued Rational, which
    // is what keeps a large `n/1` from saturating on the scale-up below.
    if (scale % value.denominator == 0) {
        auto exact = value;
        exact.decimalPlaces = DecimalPlaces{wanted};
        return exact;
    }

    auto const scaled = value * Rational{Numerator{scale}, Denominator{1}, DecimalPlaces{wanted}};
    auto const whole = trunc(scaled);
    auto const fraction = abs(scaled - Rational{whole, DecimalPlaces{wanted}});
    auto const tie = fraction <=> Rational{Numerator{1}, Denominator{2}, DecimalPlaces{wanted}};

    bool roundAway = std::is_gt(tie);
    if (std::is_eq(tie)) {
        // `whole` is the scaled integer, so its parity is the parity of the last
        // digit that survives the rounding.
        roundAway = mode == RoundingMode::HalfAwayFromZero || (whole % 2) != 0;
    }

    auto stepped = whole;
    if (roundAway) {
        auto const step = scaled.numerator < 0 ? std::int64_t{-1} : std::int64_t{1};
        // Unreachable unless the scale-up already saturated; stepping past
        // INT64_MAX would be UB, so decline rather than commit it.
        if (!detail::addOverflows(whole, step)) {
            stepped = whole + step;
        }
    }
    return Rational{Numerator{stepped}, Denominator{scale}, DecimalPlaces{wanted}};
}

namespace detail {

/// @brief A value times `10^places`, rounded to an integer: the magnitude in 128 bits and the sign.
struct ScaledRounding {
    /// @brief `|value| * 10^places`, rounded.
    U128 magnitude;
    /// @brief Whether the value is negative and does not round to zero.
    bool negative = false;
};

/// @brief Rounds `value * 10^places` to an integer, computed in 128 bits so it never saturates.
///
/// `|numerator| * 10^places` is below 2^63 * 10^18 < 2^123, so the product and the quotient by the denominator fit.
/// The quotient is raised by one when twice the remainder passes the denominator, or equals it and @p mode is half
/// away from zero or the quotient is odd.
/// @param value  The value.
/// @param places The places, at most `kMaxDecimalPlaces`.
/// @param mode   The tie-breaking rule.
/// @return The rounded scaled magnitude and its sign.
[[nodiscard]] constexpr ScaledRounding roundScaled(const Rational& value, std::uint32_t places,
                                                   RoundingMode mode) noexcept {
    auto const scale = static_cast<std::uint64_t>(powerOfTen(std::min(places, kMaxDecimalPlaces)));
    auto const denominator = static_cast<std::uint64_t>(value.denominator);
    U128 const product = mulU64(absU64(value.numerator), scale);
    // The denominator is positive, so the division is defined.
    U128Division const division =
        divModU128(product, U128{.hi = 0, .lo = denominator}).value_or(U128Division{.quotient = product});
    // The remainder is below the denominator, below 2^63, so twice it fits a limb.
    std::uint64_t const twice = division.remainder.lo * 2U;
    bool const odd = (division.quotient.lo & 1U) != 0;
    bool const raise =
        twice > denominator || (twice == denominator && (mode == RoundingMode::HalfAwayFromZero || odd));
    U128 magnitude = division.quotient;
    if (raise) {
        // The quotient is below 2^123, so one more fits.
        magnitude = checkedAddU128(magnitude, U128{.hi = 0, .lo = 1}).value_or(magnitude);
    }
    return ScaledRounding{.magnitude = magnitude, .negative = value.numerator < 0 && magnitude != U128{}};
}

}  // namespace detail

/// @brief Rounds to a fixed number of decimal places exactly, or reports that the result does not fit.
///
/// The value nearest @p value among the multiples of `10^-places`, ties resolved by @p mode, tagged at @p places.
/// The scale-up is computed in 128 bits, so unlike `roundToDecimalPlaces` it never saturates: `10/3` at 18 places is
/// `3.333333333333333333`, whose scaled product passes `int64` on the way but whose result fits. The result is empty
/// only when the rounded value's canonical numerator does not fit an `int64`, as for `28/3` at 18 places.
/// @param value  The value to round.
/// @param places The places; clamped to `[0, kMaxDecimalPlaces]`.
/// @param mode   The tie-breaking rule.
/// @return The rounded value, or empty when it is not representable.
[[nodiscard]] constexpr std::optional<Rational> checkedRoundToDecimalPlaces(const Rational& value,
                                                                            DecimalPlaces places,
                                                                            RoundingMode mode) noexcept {
    std::uint32_t const wanted = std::min(places.value, kMaxDecimalPlaces);
    detail::ScaledRounding const rounded = detail::roundScaled(value, wanted, mode);
    auto const scale = static_cast<std::uint64_t>(detail::powerOfTen(wanted));
    // Reduce by gcd(magnitude, 10^places) = gcd(magnitude mod 10^places, 10^places) before asking whether it fits.
    auto const byScale = detail::divModU128(rounded.magnitude, detail::U128{.hi = 0, .lo = scale});
    if (!byScale) {
        return std::nullopt;
    }
    std::uint64_t const divisor = std::gcd(byScale->remainder.lo, scale);
    auto const reduced = detail::divModU128(rounded.magnitude, detail::U128{.hi = 0, .lo = divisor});
    constexpr auto maxNumerator = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (!reduced || reduced->quotient.hi != 0 || reduced->quotient.lo > maxNumerator) {
        return std::nullopt;
    }
    std::uint64_t const magnitude = reduced->quotient.lo;
    // Negated through unsigned arithmetic: the magnitude is at most INT64_MAX, so the result is in range.
    auto const numerator =
        rounded.negative ? static_cast<std::int64_t>(0ULL - magnitude) : static_cast<std::int64_t>(magnitude);
    return Rational{Numerator{numerator}, Denominator{static_cast<std::int64_t>(scale / divisor)},
                    DecimalPlaces{wanted}};
}

namespace detail {

/// @brief The square root of a fraction, correctly rounded at a number of places.
///
/// The root is of `M = numerator / denominator`, where @p numerator is the fraction's numerator already scaled by
/// `10^(2 * places)`; the result is `q / 10^places` with `q = floor(sqrt(floor(M)))`, which is `floor(sqrt(M))`,
/// raised by one when `M > (q + 1/2)^2`, or when `M = (q + 1/2)^2` and @p mode is half away from zero or `q` is odd.
/// The tie reads the remainder of `M`, not only its integer part: an integer part alone never equals
/// `(q + 1/2)^2` and misses every value just above one (`sqrt(6.3)` at 0 places would be 2). With
/// `M = F + R / B`, `M` passes `q^2 + q + 1/4` when `F - q^2 > q`, or when `F - q^2 = q` and `4R > B`, which reads
/// as `R > floor(B / 4)`; it equals it when `F - q^2 = q`, `B` is a multiple of 4 and `R = B / 4`. Every step is an
/// integer operation in 128 bits.
/// @param numerator   The scaled numerator.
/// @param denominator The denominator, not zero.
/// @param places      The places of the result, at most `kMaxDecimalPlaces`.
/// @param mode        The tie-breaking rule.
/// @return The root at @p places, or empty when its numerator does not fit an `int64`.
[[nodiscard]] constexpr std::optional<Rational> roundSqrtOfFraction(U128 numerator, U128 denominator,
                                                                    std::uint32_t places, RoundingMode mode) noexcept {
    auto const division = divModU128(numerator, denominator);
    if (!division || places > kMaxDecimalPlaces) {
        return std::nullopt;
    }
    std::uint64_t root = isqrtU128(division->quotient);
    // F - q^2 >= 0, since q is the floor of F's root.
    U128 const excess = wrappingSubU128(division->quotient, mulU64(root, root));
    U128 const rootWide{.hi = 0, .lo = root};
    U128 const quarter = shiftRightU128(denominator, 2);
    bool const exactQuarter = (denominator.lo & 3U) == 0;
    bool raise = excess > rootWide;
    if (excess == rootWide) {
        bool const tie = exactQuarter && division->remainder == quarter;
        raise = division->remainder > quarter || (tie && (mode == RoundingMode::HalfAwayFromZero || (root & 1U) != 0));
    }
    constexpr auto maxNumerator = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (root > maxNumerator || (raise && root == maxNumerator)) {
        return std::nullopt;
    }
    if (raise) {
        ++root;
    }
    return Rational{Numerator{static_cast<std::int64_t>(root)}, Denominator{powerOfTen(places)},
                    DecimalPlaces{places}};
}

/// @brief The decimal digits of a 128-bit integer.
/// @param value The integer.
/// @return Its digits, without leading zeros; `"0"` for zero.
[[nodiscard]] inline std::string decimalDigitsU128(U128 value) {
    constexpr std::uint64_t chunk = 10'000'000'000'000'000'000ULL;
    std::string out;
    while (value.hi != 0) {
        // A non-zero high limb makes the value at least 2^64 > 10^19, so the quotient is not zero.
        U128Division const division = divModU128(value, U128{.hi = 0, .lo = chunk}).value_or(U128Division{});
        std::string const digits = std::to_string(division.remainder.lo);
        out.insert(0, std::string(19 - digits.size(), '0') + digits);
        value = division.quotient;
    }
    return std::to_string(value.lo) + out;
}

}  // namespace detail

inline std::expected<Rational, RationalError> Rational::fromFloat(double value,
                                                                  DecimalPlaces wantedPrecision) noexcept {
    return detail::fromFloatImpl(value, wantedPrecision);
}

inline std::expected<Rational, RationalError> Rational::fromFloat(float value,
                                                                  DecimalPlaces wantedPrecision) noexcept {
    return detail::fromFloatImpl(value, wantedPrecision);
}

inline std::expected<Rational, RationalError> Rational::fromFloat(long double value,
                                                                  DecimalPlaces wantedPrecision) noexcept {
    return detail::fromFloatImpl(value, wantedPrecision);
}

inline double Rational::toDouble(std::uint32_t requestedDecimalPlaces) const noexcept {
    auto const scale = detail::powerOfTen(requestedDecimalPlaces);
    if (scale == 0) {
        return static_cast<double>(numerator) / static_cast<double>(denominator);
    }
    // Rounded exactly first, half away from zero as the decimal display rounds, then converted. Rounding the
    // quotient as a double instead misses a tie the double cannot hold: 201/200 is 1.00499... in binary, so it
    // would round to 1.00 while the display shows 1.01.
    auto const rounded = detail::roundScaled(*this, requestedDecimalPlaces, RoundingMode::HalfAwayFromZero);
    auto const unsignedScale = static_cast<std::uint64_t>(scale);
    // Below 2^53 the rounded magnitude is an exact double, so one division gives the double nearest the decimal.
    constexpr std::uint64_t kExactInDouble = std::uint64_t{1} << 53U;
    double value = 0.0;
    if (rounded.magnitude.hi == 0 && rounded.magnitude.lo < kExactInDouble) {
        value = static_cast<double>(rounded.magnitude.lo) / static_cast<double>(unsignedScale);
    } else {
        // Past it the digits are lost anyway; the whole part is converted on its own, so an integer-valued
        // Rational converts as its numerator does. Its magnitude is below 2^63, so the quotient fits a limb.
        auto const split = detail::divModU128(rounded.magnitude, detail::U128{.hi = 0, .lo = unsignedScale})
                               .value_or(detail::U128Division{});
        value = static_cast<double>(split.quotient.lo) +
                (static_cast<double>(split.remainder.lo) / static_cast<double>(unsignedScale));
    }
    return rounded.negative ? -value : value;
}

}  // namespace morph::math

// ---------------------------------------------------------------------------
// Glaze wire codec: {"num":..,"den":..,"dp":..}, canonicalised on read.
// ---------------------------------------------------------------------------

/// @brief Routes Rational serialisation through `setWire`/`getWire` so every
///        deserialised value passes the canonicalising constructor.
template <>
struct glz::meta<morph::math::Rational> {
    static constexpr auto value = glz::custom<&morph::math::Rational::setWire, &morph::math::Rational::getWire>;
    static constexpr std::string_view name = "Rational";
};

namespace glz::detail {

/// @brief Schema for Rational: the `Wire` object shape. Without this the
///        `glz::custom` codec above would degrade the generated schema to
///        "accepts anything".
template <>
struct to_json_schema<morph::math::Rational> {
    template <auto Opts>
    static void op(auto& outSchema, auto& defs) {
        to_json_schema<morph::math::Rational::Wire>::template op<Opts>(outSchema, defs);
    }
};

}  // namespace glz::detail

/// @brief Stable shape tag for `Rational`, so a payload fingerprint can tell a
///        `Rational` field from a `Timestamp` or a `Quantity` one.
///
/// Its `glz::meta` above routes serialisation through `setWire`/`getWire`, so
/// there are no reflected members for `payloadShape` to decompose and the
/// field would otherwise render as the bare opaque tag — making a retype
/// between two such types invisible to `journal::replay()`'s mismatch gate.
/// The name is spelled here rather than derived from `glz::name_v`, which is
/// compiler-dependent. See `morph/core/payload_shape_tag.hpp`.
template <>
struct morph::model::PayloadShapeTag<morph::math::Rational> {
    /// @brief This type's stable shape name.
    /// @return `"rational"`.
    static constexpr std::string_view name() noexcept { return "rational"; }
};

// ---------------------------------------------------------------------------
// std::format support.
// ---------------------------------------------------------------------------

/// @brief std::format support for `morph::math::Rational`.
///
/// Empty specs print the exact rational form (`n/d`, or `n` when integer).
/// Non-empty specs are forwarded to `std::formatter<double>` on `toDouble()`.
template <>
struct std::formatter<morph::math::Rational> {
    bool delegateToDouble{false};
    std::formatter<double> doubleFormatter;

    constexpr auto parse(std::format_parse_context& ctx) {
        if (ctx.begin() == ctx.end() || *ctx.begin() == '}') {
            return ctx.begin();
        }
        delegateToDouble = true;
        return doubleFormatter.parse(ctx);
    }

    auto format(const morph::math::Rational& value, std::format_context& ctx) const {
        if (delegateToDouble) {
            return doubleFormatter.format(value.toDouble(), ctx);
        }
        if (value.denominator == 1) {
            return std::format_to(ctx.out(), "{}", value.numerator);
        }
        return std::format_to(ctx.out(), "{}/{}", value.numerator, value.denominator);
    }
};
