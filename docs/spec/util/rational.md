# `Rational`, `DecimalPlaces`, `RationalError` — design

`morph::math::Rational` is a small, value-semantic, trivially-copyable struct
representing the exact rational number `numerator/denominator` with
`std::int64_t` components. It carries a runtime decimal-precision tag as a
strong type (`DecimalPlaces`). Arithmetic is exact — sums, differences,
products, and quotients are reduced to canonical form with no floating-point
rounding error. The precision tag affects only decimal scaling
(`Rational::fromFloat`) and rounding (`Rational::toDouble`, formatting); it
never changes a stored value.

Adapted from LASTRADA `JPMath/Rational.hpp`. The strong types are
self-contained (`DecimalPlaces`, `Numerator`, `Denominator`), and a Glaze wire
codec round-trips the type through the morph JSON wire with its invariants
restored on read. The header is `include/morph/util/rational.hpp`.

## Contents

- [Invariants](#invariants)
- [Support types](#support-types)
- [Construction](#construction)
- [Arithmetic](#arithmetic)
- [Overflow & value-range envelope](#overflow--value-range-envelope)
- [Mixed-type expressions (expected propagation)](#mixed-type-expressions-expected-propagation)
- [Conversion helpers](#conversion-helpers)
- [Rounding helpers (free functions)](#rounding-helpers-free-functions)
- [Comparison](#comparison)
- [Formatting](#formatting)
- [Wire and schema](#wire-and-schema)
- [API reference](#api-reference)
- [Design decisions](#design-decisions)
- [Payload shape tag](#payload-shape-tag)
- [Cross-references](#cross-references)
- [Limitations](#limitations)

## Invariants

Every public operation that produces a `Rational` restores:

- `denominator > 0` (strictly positive — never zero, never negative)
- `gcd(|numerator|, denominator) == 1`
- canonical zero is `0/1`
- `0 <= decimalPlaces.value <= kMaxDecimalPlaces`

All sign lives in the numerator.

**No default precision.** Every call site states the precision it intends, e.g.
`Rational{Numerator{1}, Denominator{3}, DecimalPlaces{9}}`. Precision is capped at `kMaxDecimalPlaces`
(18, the largest `k` for which `10^k` fits in `int64_t`); out-of-range values
assert in debug and clamp into `[0, kMaxDecimalPlaces]` in release. Zero decimal places is a
legal, first-class precision — a whole-number value (a zero-decimal currency such as JPY/KRW, or
a plain integer count) declares `DecimalPlaces{0}` and carries no fractional digit at all.

The struct never throws. Operations that may fail (zero divisor, non-finite
floating-point input, overflow during decimal scaling) return
`std::expected<Rational, RationalError>`.

## Support types

| Type | Role |
|---|---|
| `DecimalPlaces` | Strong type for a decimal-precision count. Prevents the precision from being confused with a numerator or denominator at a call site. Explicit construction; default-constructed `value` is `0`. |
| `Numerator` | Strong type for a Rational numerator. Prevents numerator/denominator argument swapping at construction sites. Explicit construction. |
| `Denominator` | Strong type for a Rational denominator. Explicit construction; must never be zero after canonicalisation. |
| `RationalError` | `enum class : std::uint8_t` with three values: `DivisionByZero`, `NotFinite` (non-finite float input), `Overflow` (scaled magnitude exceeds `int64_t`). |
| `RoundingMode` | `enum class : std::uint8_t` with two values: `HalfAwayFromZero` (the default everywhere) and `HalfEven`. Selects how `roundToDecimalPlaces` resolves an exact tie. See [Rounding helpers](#rounding-helpers-free-functions). |
| `kMaxDecimalPlaces` | `constexpr std::uint32_t = 18` — largest decimal precision supported. |

## Construction

| Path | Signature / example | Notes |
|---|---|---|
| Default | `Rational() noexcept` | Canonical zero (`0/1`) at precision 1. |
| Whole integer | `Rational(int64_t, DecimalPlaces) noexcept` | Stores `whole/1` at the given precision; clamped. |
| Full | `Rational(Numerator, Denominator, DecimalPlaces) noexcept` | Canonicalises: flips sign, reduces by gcd, clamps zero denominator to 1. |
| `from` | `static expected<Rational, RationalError> from(Numerator, Denominator, DecimalPlaces) noexcept` | Validating factory — rejects `denominator == 0` with `DivisionByZero` instead of clamping. |
| `fromFloat` | `static expected<Rational, RationalError> fromFloat(double/float/long double, DecimalPlaces) noexcept` | Lifts a floating-point value to a rational scaled to the requested precision: the input's **exact binary value**, rounded to `dp` places half away from zero (see [`fromFloat` rounds the exact value](#fromfloat-rounds-the-exact-value)). Returns `NotFinite` for NaN/Inf, `Overflow` when the rounded scaled magnitude exceeds `int64_t`. Not `constexpr`. All three overloads forward to one `fromFloatImpl` template. The result denominator is `10^dp` before canonicalisation. |
| `zero(p)` | `static constexpr Rational zero(DecimalPlaces) noexcept` | `0/1` at the given precision. |
| `one(p)` | `static constexpr Rational one(DecimalPlaces) noexcept` | `1/1` at the given precision. |

**Wire path.** The Glaze deserialisation path (`setWire`) rebuilds through the
canonicalising constructor, silently clamping what it cannot represent
(`den == 0`, out-of-range `dp`, a component whose magnitude does not fit)
instead of asserting, and counting the clamp for the decoding layer to act on.
See [Decoding cannot fail](#decoding-cannot-fail-so-the-clamp-is-reported-instead).

## Arithmetic

**Binary arithmetic propagates `std::max` of the two operands' `decimalPlaces`**
— the wider precision wins. Comparison (`<=>`, `==`) is purely value-based on
the canonical `(numerator, denominator)` pair and ignores `decimalPlaces`.

| Operation | Returns | Notes |
|---|---|---|
| `operator+`, `operator-`, `operator*` (plain `Rational` × `Rational`) | `Rational` | `noexcept`, return a bare `Rational` — no error channel. This means *representable* results never fail; it does **not** mean the operation cannot go wrong. Reduced int64 cross-terms exceeding ~2^63 **saturate** at `±INT64_MAX/1` and log at `error`; the result is clamped and inexact, and the return type does not say so (see [Overflow & value-range envelope](#overflow--value-range-envelope)). Reduce-before-multiply (Knuth 4.5.1) to extend safe int64 range. Cross-cancellation before multiplication. |
| `operator/`, `dividedBy` (plain `Rational` ÷ `Rational`) | `expected<Rational, RationalError>` | `DivisionByZero` when divisor's numerator is zero — and **that is the only error it reports.** Implemented by multiplying `*this` by the reciprocal (`den/num`, sign carried onto the numerator), so it **also propagates `max` precision**, and so it **saturates on overflow exactly like `operator*`**: an out-of-envelope quotient clamps to `±INT64_MAX/1`, logs at `error`, and is still returned as a *successful* `expected`. Use `checkedDiv` to have that reported. |
| `operator-` (unary) | `Rational` | Negates numerator. Precision preserved. **Negating `INT64_MIN` overflows.** |
| `reciprocal` | `expected<Rational, RationalError>` | Multiplicative inverse. `DivisionByZero` when the value is zero. **Precision is the operand's own `decimalPlaces`, not `max`** (it is a unary operation with no second operand to widen against). |
| `operator+=`, `-=`, `*=` (in-place) | `Rational&` | Mutate `*this`, widen precision to `max`, canonicalise. |

## Overflow & value-range envelope

`Rational` is **fixed-width `int64` arithmetic, not a bignum.** Both the
numerator and denominator are `std::int64_t`, and the additive/multiplicative
operators do their intermediate math in that same 64-bit type. This gives the
type a hard value-range envelope that the `noexcept` signatures do not advertise.

**`operator+` / `operator-` / `operator*` are `noexcept` and return a bare
`Rational` — but they can still be wrong.** The reduce-before-multiply and
cross-cancellation steps (Knuth 4.5.1) push the point at which the intermediate
products would overflow, but they do not eliminate it. When a reduced cross-term
would exceed ~2^63 the operator detects that *before* forming the product or
sum, saturates toward the correctly-signed `±INT64_MAX/1`, and logs the clamp at
`error`. It is **not** undefined behaviour — but the result is clamped and
inexact, and nothing in the return type distinguishes it from an exact one:

- `operator+=` / `operator-=` compute `numerator * rightDenominatorScaled ±
  rhs.numerator * leftDenominatorScaled` and `denominator *
  rightDenominatorScaled`. Adding two fractions over large *coprime*
  denominators (nothing to cancel) grows the common denominator toward
  `d1 * d2`; both the scaled numerator and the product denominator can pass 2^63.
- `operator*=` cross-cancels first, but a genuinely large coprime product
  (`reducedLeftNumerator * reducedRightNumerator`, likewise the denominators)
  still overflows.

Because these operators have no error channel, a saturated result is **not
distinguishable from an exact one by the caller** — it is a clamped `Rational`,
never a `RationalError`. It is not silent to the *operator*, though: every clamp
logs at `error` naming the operation *and the one `checked*` helper that
reports it*, and `checkedAdd` / `checkedSub` / `checkedMul` / `checkedDiv`
return `std::expected` for a caller that needs to branch on it.

**`operator/` is not the exception it looks like.** It returns
`std::expected`, but it spends that channel on the divisor-is-zero check
alone: division is multiplication by the reciprocal, and that multiplication
saturates like any other, so an overflowing quotient comes back as a
*successful* `expected` holding a clamp. `INT64_MAX ÷ (1/1000000)` is such a
case — the exact quotient is `9223372036854775807000000`, and the returned
value is `INT64_MAX/1` with `has_value() == true`. All four operations
therefore follow one policy (saturate, log, offer a `checked*` opt-out); the
`expected` on `/` narrows what "success" means rather than widening it. The
fallibility is still inverted: the operation that almost cannot fail is the one
that reports through the type system, while the ones that can genuinely go out
of envelope report through the log (see [Limitations](#limitations)).

**`dp` → approximate maximum representable magnitude.** A value scaled to
precision `dp` (as `fromFloat` builds it) has denominator `10^dp`, so the
largest magnitude whose scaled numerator still fits `int64` is roughly
`INT64_MAX / 10^dp ≈ 9.22e18 / 10^dp`:

| `dp` | denominator `10^dp` | approx. max magnitude |
|---|---|---|
| 1 | 10 | ~9.2e17 |
| 2 | 100 | ~9.2e16 |
| 4 | 10^4 | ~9.2e14 |
| 6 | 10^6 | ~9.2e12 |
| 9 | 10^9 | ~9.2e9 (≈ 9.2 billion) |
| 12 | 10^12 | ~9.2e6 (≈ 9.2 million) |
| 15 | 10^15 | ~9223 |
| 18 | 10^18 | **≈ 9.2** |

At the maximum precision `dp = 18` the representable magnitude is only about
**±9.2** — a value tagged with 18 decimal places has essentially spent its whole
`int64` budget on the fractional part. `fromFloat` guards this edge explicitly,
but the arithmetic operators downstream do **not** re-check it: an intermediate
result that leaves the envelope saturates (and logs), regardless of the entry
guard.

The `fromFloat` guard is **exact**. The rounded scaled magnitude `m` is
computed in integer arithmetic (below), and the result is `Overflow` when `m`
exceeds `INT64_MAX` for a positive input, or `2^63` for a negative one.
`-2^63` is accepted because it is `INT64_MIN`; the canonicalising constructor
then clamps that numerator to `-INT64_MAX` with an `error` log, as it does
everywhere. The bound is checked after rounding, so a value whose scaled
magnitude is `2^63 - 0.5` (`922337203685477580.75` at `dp = 1` on x86's 80-bit
`long double`) rounds up to `2^63` and is `Overflow`, not a poisoned numerator.

<a id="fromfloat-rounds-the-exact-value"></a>
**`fromFloat` rounds the exact value.** A finite `float`, `double` or
`long double` is exactly `s * 2^e` for an integer significand `s`. `fromFloat`
**must** return the multiple of `10^-dp` nearest that exact value, a tie
rounded half away from zero, and the result **must** be the same on every
platform for the same input type. It computes `s * 5^dp * 2^(e + dp)` in
192-bit integer arithmetic and rounds at the binary point: the bit just below
it decides, because half away from zero rounds up exactly when the discarded
part is at least one half. No intermediate is a floating-point number, so the
width of `long double` on the platform does not enter. Consequences, each
checked in with its expected value. The rows at 5 and 18 places are wrong if the
product with `10^dp` is rounded to a floating-point type first, a 64-bit
significand as much as a 53-bit one:

| Input | `dp` | Exact binary value | Result |
|---|---|---|---|
| `0.695` | 2 | `0.69499999999999995115…` | `69/100` |
| `0.015` | 2 | `0.01499999999999999944…` | `1/100` |
| `1.115` | 2 | `1.11499999999999999112…` | `111/100` |
| `0.285` | 2 | `0.28499999999999997558…` | `7/25` |
| `1.005` | 2 | `1.00499999999999989342…` | `1` |
| `0.049685` | 5 | `0.04968499999999999999777…` | `621/12500` |
| `434.535145` | 5 | `434.53514499999999998181…` | `21726757/50000` |
| `8.736997504447686` | 18 | `8.73699750444768596935…` | `8736997504447685969/10^18` |
| `9.22337203685477` | 18 | `9.22337203685476936243…` | `9223372036854769362/10^18` |
| `0.125` | 2 | `0.125` (a true tie) | `13/100` |
| `2.5` | 0 | `2.5` (a true tie) | `3` |
| `0.695F` | 2 | `0.69499999284744262695…` | `69/100` |

`fromFloat(x, dp)` and `roundToDecimalPlaces(r, dp, HalfAwayFromZero)` **agree**
whenever `r` is exactly `x`'s value: `0.695` is `6260003482044989 / 2^53`, and
both give `69/100`. The same rule is `toDouble(n)`'s in the other direction.
The decimal a user typed is not what is rounded: `0.695` typed is `0.70` to
two places, but the `double` it became is below the tie. A caller that wants
the typed decimal keeps it as text or as a `Rational` instead of going through
a `double`.

**`INT64_MIN` negation hazards.** `INT64_MIN` (`-2^63`) has no positive
counterpart in `int64`, so every place that negates a component is a latent UB
site when that exact value reaches it:

- **unary `operator-`** — `Rational{Numerator{-numerator}, ...}`: negating an
  `INT64_MIN` numerator overflows.
- **`from`** — guards **only** `denominator == 0`; it does not screen
  `INT64_MIN` components, so a hostile-but-nonzero `(INT64_MIN, …)` pair flows
  straight into the canonicalising constructor.
- **`reciprocal`** — negates the numerator in the `numerator < 0` branch;
  `INT64_MIN` there overflows.
- **Rendering** (`morph::units::detail::formatRationalDecimal`) — **not one of
  these.** It takes the numerator's magnitude through `detail::absU64`, which
  negates in unsigned arithmetic. Negating in `int64_t` there is UB that UBSan
  catches, and it is reachable: the whole-integer
  `Rational{value, DecimalPlaces{n}}` constructor does not canonicalise, so the
  clamp never runs on that path, and `numerator` is public.
- **`canonicalise`** — **not one of these either.** It clamps an `INT64_MIN`
  numerator to `-INT64_MAX` (with an `error`-level log, `reportClamp`) *before*
  any sign flip, and computes the gcd through `detail::absU64`, which negates in
  unsigned arithmetic. Since it is the shared sink for every constructor and
  operator, a value that reaches it is safe.

The wire codec (`setWire`) also defends independently: it maps an `INT64_MIN`
`num`/`den` to `-INT64_MAX` *before* constructing, so untrusted input never
reaches the trap value at all.

The entry points that do **not** canonicalise are where the hazard remains — the
whole-integer `Rational{value, DecimalPlaces{n}}` constructor retains its
numerator verbatim, and `numerator` is a public member. A UB site reached that
way is a confirmed, not a hypothetical, shape.

### Checked arithmetic

`operator+`/`operator-`/`operator*` are fixed-width `std::int64_t` arithmetic,
and at ledger-realistic magnitudes overflow is reachable — summing dp=2 legs of
10^9 minor units overflows at exactly `INT64_MAX / 10^9 + 1` rows.

**The operators saturate; they never overflow.** When the exact result — or any
intermediate cross-term needed to reach it — does not fit, the operator logs at
`error` and clamps to the largest representable magnitude *of the correct
sign*, rather than committing signed-overflow undefined behaviour. The sign
comes from exact comparison (`a + b` compares `a` against `-b`), not from the
operands' magnitudes, so a mixed-sign case whose cross-terms overflow still
saturates in the mathematically correct direction.

Saturation rather than an exception because these operators are used inside
strand-bound model code and in `constexpr` expressions, where a throwing
`noexcept` operator would terminate, while leaving the overflow undefined is
what saturation exists to stop. A clamped value is wrong, but it is *defined*
wrong, and it is logged.

**The operators keep `noexcept`,** including when the overflow path logs, and
they need no local guard to do it: `morph::log`'s helpers are themselves
`noexcept` (`docs/spec/core/logger.md`, "Failure modes"), so an arithmetic
operator cannot begin failing because logging failed. If the record cannot be
emitted, the logging layer counts it in `morph::log::droppedLogRecords()`
rather than propagating. The operators need no local `try`/`catch` for it: the
guarantee belongs to the logging layer, not to each of its callers.

`canonicalise` is total for the same reason. Negating the numerator unguarded
would make a component of `INT64_MIN` undefined behaviour — reachable both by
constructing such a value directly and by *ordinary arithmetic landing on it
exactly* (`-INT64_MAX - 1` is a legal subtraction whose result is `INT64_MIN`).
Such a component is instead clamped to `-INT64_MAX` and logged, matching what
`setWire` does for the same values arriving off the wire.

`checkedAdd`, `checkedSub`, `checkedMul` and `checkedDiv` return
`std::expected<Rational, RationalError>`, yielding `RationalError::Overflow`
rather than saturating. That is the division of labour: the operators stay
usable and defined for code that can absorb a clamped value, while the checked
forms stay exact-or-nothing for code that must not — a ledger totalling rows
needs to *stop*, not carry on with a clamped balance. They check every intermediate the
operation would form **before** forming any of it — detecting signed overflow
by performing it and inspecting the result is itself undefined, so the question
has to be answered from the operands alone. An exact numerator of `INT64_MIN`
is an overflow in every checked form: the canonical form clamps it one ulp
toward zero, which the operators accept and the checked forms must not.

**The intermediate cross-terms are the binding constraint, not the result.**
`checkedAdd` rejects operand pairs whose *final* value would have been
perfectly representable but which cannot be reached without an intermediate
that overflows — for instance `1/INT64_MAX + 1/(INT64_MAX-1)`, a tiny value
with an unrepresentable common denominator. This is precisely the case a caller
cannot detect by inspecting the answer, because under the unchecked operators
there is no valid answer to inspect.

`checkedMul` checks the *cross-cancelled* factors `operator*` actually
multiplies, not the raw operands: cross-cancelling is what keeps most products
in range, so checking beforehand would reject pairs that multiply perfectly
well (`INT64_MAX/2 * 2/1` reduces to `INT64_MAX/1`).

`checkedDiv` is the exact-or-nothing form of division. `dividedBy` returns
`std::expected`, but only for the zero divisor, so a caller who checks *its*
result is told a clamped quotient succeeded. `checkedDiv` is `checkedMul`
against `rhs.reciprocal()` — the same operand pair `dividedBy` forms internally
— and it folds both failure modes into the one channel: `DivisionByZero`
propagated from `reciprocal`, `Overflow` from `checkedMul`. `dividedBy` itself
saturates: `Quantity` folds a failed division to `nullopt`
([`../error_handling.md`](../error_handling.md)), and making `/` the sole
operation that refuses to saturate would impose "overflow is fatal" on every
caller.

All four share one set of predicates (`addWouldOverflow`, `subWouldOverflow`,
`mulWouldOverflow` — the last of which `checkedDiv` reaches through
`checkedMul`), so the operators and the checked forms cannot disagree about
what overflows.

**The saturation log names its own site and its own remedy.** Each saturating
site supplies both strings: `dividedBy` reports itself and names `checkedDiv`
(although its arithmetic runs through `operator*=`, the division caller never
invoked that), and `operator+=`/`-=`/`*=` name `checkedAdd`/`checkedSub`/
`checkedMul` respectively.

## Mixed-type expressions (expected propagation)

Whenever an arithmetic expression contains an
`std::expected<Rational, RationalError>` sub-expression or a floating-point
operand, the whole expression evaluates to
`std::expected<Rational, RationalError>`. The float operand is lifted via
`Rational::fromFloat` — its precision is taken from the Rational operand's
`getDecimalPlaces()`. Errors short-circuit left to right.

```
auto const a = Rational{Numerator{7}, Denominator{2}, DecimalPlaces{9}};
auto const b = Rational{2, DecimalPlaces{9}};
auto const c = Rational{Numerator{1}, Denominator{2}, DecimalPlaces{9}};
auto result = a / b + c * 3.5;
// decltype(result) == std::expected<Rational, RationalError>
```

Implemented through constrained templates with `RationalLike`, `LiftableOperand`,
and `NeedsLifting` concepts. Valid operand combinations: Rational × Rational,
Rational × ExpectedRational, ExpectedRational × (anything liftable),
float × Rational/ExpectedRational. Two floats are not accepted (at least one
Rational-family operand must be present).

## Conversion helpers

| Member | Signature | Notes |
|---|---|---|
| `toDouble()` | `double toDouble() const noexcept` | Converts to `double`, rounded to this value's `decimalPlaces`. |
| `toDouble(n)` | `double toDouble(uint32_t) const noexcept` | Converts to `double`, rounded to `n` decimal places. Falls back to unrounded conversion when `n > 18`. |

**`toDouble` is a display/interop reading, never an exact path.** The
implementation rounds the exact value to `n` decimal places first, in integer
arithmetic and half away from zero (the decimal display's rule), giving
`m / 10^n` with `m` exact, and then converts: `double(m) / double(10^n)`, one
correctly rounded division while `m` is below 2^53.
Rounding first is what keeps a tie a tie: `201/200` is `1.005` exactly but
`1.00499…` as a `double`, so rounding the `double` quotient would give `1.00`
where the display gives `1.01`. The conversion happens in IEEE-754 `double`,
whose mantissa holds only 53 bits: past 2^53 (~9.0e15) the whole part and the
fraction are converted separately, the whole part rounded to the nearest
representable `double` as `double(numerator)` would be, so the result can
differ from the exact rational at magnitudes the `int64` components represent
perfectly. Below that, `toDouble(n)` is the `double` nearest the value the
display shows at `n` places. Past 18 places it is the unrounded quotient. Treat `toDouble` as the way to *show* or hand a
`Rational` to a floating-point consumer — never as a lossless round-trip. The
exact value lives only in the `(numerator, denominator)` pair; the empty-spec
`"{}"` format (`"n/d"`) and the wire codec are the exactness-preserving
readings.

## Rounding helpers (free functions)

Free functions in `morph::math`, found by ADL:

| Function | Signature | Notes |
|---|---|---|
| `abs` | `constexpr Rational abs(Rational) noexcept` | Absolute value. Precision preserved. |
| `ceil` | `constexpr int64_t ceil(Rational) noexcept` | Rounds toward positive infinity. |
| `floor` | `constexpr int64_t floor(Rational) noexcept` | Rounds toward negative infinity. |
| `trunc` | `constexpr int64_t trunc(Rational) noexcept` | Truncates toward zero. |
| `roundToDecimalPlaces` | `constexpr Rational roundToDecimalPlaces(Rational, DecimalPlaces, RoundingMode = HalfAwayFromZero) noexcept` | Rounds to a decimal scale **without leaving the `Rational` domain**. Changes the value, and tags the result at the requested precision. Saturates like the arithmetic operators. |
| `checkedRoundToDecimalPlaces` | `constexpr std::optional<Rational> checkedRoundToDecimalPlaces(Rational, DecimalPlaces, RoundingMode) noexcept` | The same rounding, scaled up in 128 bits so it never saturates; empty only when the rounded value's canonical numerator does not fit `int64`. The mode has no default. |

### `roundToDecimalPlaces` — rounding that stays in the domain

`ceil`/`floor`/`trunc` all return `std::int64_t`: they round to *zero* decimal
places and hand back an integer, so none of them can express "reduce this value
to two decimals and keep it a `Rational`". `roundToDecimalPlaces` (and its
checked form) is that operation, and it is what makes a declared precision
*enforceable* rather than
merely displayable — see
[forms.md, "Advertised precision is enforced on dispatch"](../forms/forms.md#advertised-precision-is-enforced-on-dispatch),
whose whole contract rests on it.

The result is the multiple of `10^-places` nearest the input, tagged at
`places`. Mechanically:

1. `places` is clamped into `[0, kMaxDecimalPlaces]` (runtime data, silently
   clamped, like every other runtime-precision entry point).
2. If `10^places % denominator == 0` the value is *already* exactly
   representable at that scale, so only the tag moves. This is the common path,
   it is allocation- and overflow-free, and it subsumes every integer-valued
   `Rational` — which is what stops a large `n/1` from saturating in step 3.
3. Otherwise the value is scaled by `10^places`, split into its truncated
   integer part and the leftover fraction, and the fraction is compared exactly
   against `1/2` (through `Rational::operator<=>`, i.e. in 128 bits — never a
   `double`). A fraction greater than a half steps the magnitude away from zero;
   an exact half is resolved by the `RoundingMode`.

**The default is `HalfAwayFromZero`, and that is a deliberate choice against the
prevailing standards default.** IEEE 754-2008 decimal, Python `decimal` and
JSR-354 all default to banker's rounding, because half-away-from-zero biases a
long sum upward. morph defaults the other way because its *display* path —
`morph::units::detail::formatRationalDecimal`, the only decimal renderer in the
framework — is hard-wired to round half away from zero. A stored value reconciled
with `HalfEven` would disagree with the digits the submitter's form had already
shown them for every tie, which is the exact display-vs-storage split the
enforcement contract exists to eliminate. `HalfEven` is offered as a parameter so
a caller bound by a jurisdiction that mandates it can opt in, knowingly trading
that agreement away; changing the *default* would require making the formatter
mode-aware first.

**Saturation.** Step 3 multiplies by `10^places` through the saturating
`operator*=`, so a value whose scaled form leaves `int64` range clamps to
`±INT64_MAX` and logs at `error`, exactly like `+`/`-`/`*`. Step 2 means this
cannot happen for a value already representable at the target scale.

**`checkedRoundToDecimalPlaces`** computes the scale-up and the tie in 128 bits
and reduces by `gcd(magnitude, 10^places)` before asking whether the result
fits, so a value whose *scaled* form passes `int64` but whose rounded result
fits is still rounded exactly: `10/3` at 18 places is `3.333333333333333333`.
It returns empty only when the rounded value itself is not representable, as
for `28/3` at 18 places. A caller who must not show or store a clamped value
uses it.

## Comparison

| Operation | Notes |
|---|---|
| `operator<=>` | Three-way comparison. **Value-only: ignores `decimalPlaces`.** Exact for the full int64 range: cross-products computed in 128 bits (via `detail::mulU64`, a 64×64→128-bit product using `unsigned __int128` on GCC/Clang, portable 32-bit limbs on MSVC). Sign-checked first; zero short-circuits. |
| `operator==` | **Value-only: ignores `decimalPlaces`.** Returns `true` when canonical pairs are identical. |

## Formatting

`std::format` support is split by the supplied spec:

| Spec | Output | Example |
|---|---|---|
| empty `"{}"` | Exact rational form — `"n/d"`, or `"n"` when integer | `"7/2"`, `"3"` |
| non-empty `"{:.3f}"` | Delegated to `std::formatter<double>` on `toDouble()` | `"3.500"` |

Implemented as a `std::formatter<Rational>` specialisation with a
`delegateToDouble` flag set during `parse`.

**Neither spec is the exact decimal.** The empty spec prints the fraction, and
the non-empty spec leaves the exact domain — `std::format("{:.0f}", …)` on
`9007199254740993/1` prints `9007199254740992`, since `toDouble()` cannot
represent `2^53 + 1`. Code holding a `Quantity` that wants the exact decimal as
text calls `morph::units::toDecimalString(quantity)` (see
`quantity_type.md`, *How a value prints*), which is an integer long division and
never forms a `double`. A bare `Rational` has no public decimal renderer of its
own: `detail::formatRationalDecimal` lives in `morph::units::detail` and is
excluded from the published reference.

## Wire and schema

Over the morph JSON wire a `Rational` travels as the object
`{"num":617,"den":50,"dp":2}`. Reading goes through the canonicalising
constructor, so a non-canonical payload (`1234/100`) or a hostile one
(`den == 0`, out-of-range `dp`) always lands as a valid, reduced value.

The Glaze codec (`glz::meta<Rational>`) uses `glz::custom<setWire, getWire>` to
route serialisation through the `Wire` struct. A `to_json_schema<Rational>`
specialisation preserves schema shape by delegating to `Wire`'s schema. The
`glz::meta` also fixes the schema type name to `"Rational"`.

### Decoding cannot fail, so the clamp is reported instead

`setWire` rebuilds through the canonicalising constructor, which clamps rather
than rejects. `{"num":5,"den":0,"dp":2}` therefore decodes to a plausible
`5/1`, and nothing downstream can tell the value was altered.

`Rational` reports the fact and stops there. `Wire::validate()` is the
predicate — non-canonical but representable input (`4/8`, a negative `den`) is
**valid**, since reducing and sign-normalising round-trip the same value — and
`WireClampScope` counts clamps across a decode:

```cpp
morph::math::WireClampScope clamps;
if (auto err = glz::read<opts>(action, json)) { ... }
if (clamps.clamped() != 0) { /* reject the payload */ }
```

Deciding what a clamp *means* is not this type's call. The same clamp is a
protocol violation when the bytes came off a socket and a harmless
normalisation when a local caller wrote them, and only the decoding layer
knows which. `ActionTraits<A>::fromJson` is that layer for action payloads —
`morph::wire` carries an execute envelope's `body` as an opaque string and
never parses it, so `fromJson` is the first and only place a `Rational` inside
it is decoded — and it rejects a clamped payload with `ParseError`.

**Absent fields fall back to `Wire`'s member defaults.** A payload missing a
key decodes to that field's default — `num = 0`, `den = 1`, `dp = 1` — so `"{}"`
reads as canonical zero at precision 1 (`Rational::zero(dp1)`), overwriting
whatever the destination held. Composition with `std::optional<Rational>` works
as expected: `"null"` decodes to an empty optional, and a present object decodes
through `setWire`.

## API reference

### `Rational` — data members

| Member | Type | Invariant |
|---|---|---|
| `numerator` | `int64_t` | Carries the sign of the rational value. |
| `denominator` | `int64_t` | Strictly positive. Never zero, never negative. |
| `decimalPlaces` | `DecimalPlaces` | `0 <= value <= kMaxDecimalPlaces`. |

### `Rational` — accessors

| Member | Returns |
|---|---|
| `getDecimalPlaces()` | `DecimalPlaces` — the current precision tag. |
| `isZero()` | `bool` — `numerator == 0`. |
| `isInteger()` | `bool` — `denominator == 1`. |
| `isNegative()` | `bool` — `numerator < 0`. |

### Checked arithmetic (free functions in `morph::math`)

| Function | Signature |
|---|---|
| `checkedAdd(a, b)` | `constexpr expected<Rational, RationalError> noexcept` — exact sum, or `Overflow`. |
| `checkedSub(a, b)` | `constexpr expected<Rational, RationalError> noexcept` — exact difference, or `Overflow`. |
| `checkedMul(a, b)` | `constexpr expected<Rational, RationalError> noexcept` — exact product, or `Overflow`. |
| `checkedDiv(a, b)` | `constexpr expected<Rational, RationalError> noexcept` — exact quotient, or `DivisionByZero`, or `Overflow`. `checkedMul` against `b.reciprocal()`; the form `dividedBy`/`operator/` do not provide, since those saturate and report success. |

### `Rational` — wire helpers

| Member | Signature |
|---|---|
| `setWire(Wire)` | `void noexcept` — rebuilds through the canonicalising constructor, clamping what it cannot represent and counting the clamp. |
| `Wire::validate()` | `constexpr bool noexcept` — whether these raw values decode without being clamped. |
| `WireClampScope` | Scoped observer: how many `Rational` values were clamped while decoding. |
| `getWire()` | `Wire noexcept` — canonical members ready for JSON encoding. |
| `struct Wire` | `{ int64_t num; int64_t den; uint32_t dp; }` — flat JSON representation. |

### `Rational` — `constexpr` non-member operators

```
Rational operator+(Rational, Rational) noexcept;
Rational operator-(Rational, Rational) noexcept;
Rational operator*(Rational, Rational) noexcept;
expected<Rational, RationalError> operator/(Rational, Rational) noexcept;
```

### `Rational` — mixed-type operator templates (namespace `morph::math`)

```
// At least one operand must be Rational-family; at least one must be
// ExpectedRational or float; both operands must be liftable. Two plain
// Rationals fail the NeedsLifting clause and take the non-template path.
template <typename Left, typename Right>
  requires (RationalLike<Left> || RationalLike<Right>)
        && (NeedsLifting<Left> || NeedsLifting<Right>)
        && (LiftableOperand<Left> && LiftableOperand<Right>)
expected<Rational, RationalError> operator+(Left const&, Right const&) noexcept;
// Same for -, *, /
```

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| Precision | **Runtime tag (`DecimalPlaces`), not compile-time** | Precision is a property of the *value*, not the *type* — it is set by the data source and propagates through arithmetic dynamically. A compile-time tag would make every precision a distinct type, breaking cross-precision arithmetic without explicit conversion. |
| No default precision | **Caller must supply `DecimalPlaces` at every construction** | Prevents accidental use of a wrong or unknown precision. Every call site states what it intends. |
| Strong types for numerator/denominator | **`Numerator` / `Denominator` / `DecimalPlaces`** | Prevents argument-order mistakes (`Numerator{3}, Denominator{5}` vs `Numerator{5}, Denominator{3}`). `Numerator` / `Denominator` are `explicit`, so bare `Rational{3, 5, dp}` does not compile — the strong types must be spelled out. |
| Error handling | **`std::expected<Rational, RationalError>`** | The struct never throws. Fallible operations return an expected type; the caller decides how to handle errors. Short-circuit via mixed-type expression templates propagates failures. |
| Canonicalisation on `setWire` | **Silently clamps hostile input** | Untrusted wire data (den==0, out-of-range dp, INT64_MIN) always produces a valid reduced value rather than asserting or propagating UB. |
| Comparison ignores precision | **Value-only `<=>` and `==`** | Two values equal in magnitude should compare equal regardless of how many decimals they claim. Precision is a display/rounding concern, not a value property. |
| Max-precision propagation | **Result precision = max of operands** | A computation is never less precise than its most precise input. There is no in-place retag helper; a caller needing a different tag constructs a fresh `Rational` with the desired `DecimalPlaces`. |
| Rounding mode is a parameter, defaulting to half away from zero | **`RoundingMode{HalfAwayFromZero, HalfEven}`, `HalfAwayFromZero` default** | A mode had to become visible once rounding became a *storage* operation rather than an implementation detail of display. The default follows morph's own formatter rather than the standards' `HALF_EVEN`, because the point of rounding on the dispatch path is that the stored value equals the displayed one; a `HalfEven` default would break that for every tie until the formatter learned the same mode. |
| `roundToDecimalPlaces` saturates; a separate checked form reports | **`roundToDecimalPlaces` saturates and logs; `checkedRoundToDecimalPlaces` returns `std::optional`** | The unchecked form is consistent with `+`/`-`/`*`/`/`, and rounding a value already representable at the target scale — the overwhelmingly common case, and every integer — takes a fast path that cannot overflow at all. The checked form is for a caller that must not carry on with a clamped value; it scales in 128 bits, so it fails only when the result itself does not fit. |
| 128-bit cross-product comparison | **`detail::mulU64`** | Exact ordering over the full int64 range without overflow. Uses `unsigned __int128` when available (GCC/Clang), portable 32-bit limb decomposition on MSVC. |
| Negation limitation | **`INT64_MIN` overflows** | Documented limitation. The wire codec clamps `INT64_MIN` components away for untrusted input. |
| `fromFloat` not `constexpr` | **Uses `std::frexp` / `std::isfinite`** | These standard library functions are not `constexpr`. The `fromFloat` overloads are `inline` out-of-class, `noexcept` but not `constexpr`. |

## Payload shape tag

`Rational` specialises `morph::model::PayloadShapeTag` and renders as
`rational`.

The tag exists because `Rational`'s `glz::meta` routes serialisation through
`setWire`/`getWire`, so it has no reflected members for the journal's payload
fingerprint to decompose. Without a tag it would render as the same opaque
placeholder every other custom-codec type renders as, and a field retyped
between two of them -- `Rational` to `DateTime`, say -- would leave the
fingerprint unchanged, so the journal would replay a recorded payload into a
type that no longer matches it.

See [`journal/journal.md`](../journal/journal.md) for the fingerprint itself.

## Cross-references

| Spec | Relationship |
|---|---|
| [`quantity_type.md`](quantity_type.md) | `Rational` is the **runtime substrate** for `Quantity`. A `Quantity`'s declared precision and the forms layer's `x-decimalPlaces` schema annotation both resolve, at runtime, to a `Rational`'s `DecimalPlaces` tag — the `dp` value carried on the wire and propagated through arithmetic here is exactly the precision a `Quantity` declares. The overflow envelope and `INT64_MIN` hazards documented above therefore bound `Quantity` too. |
| [`forms.md`](../forms/forms.md) | The form generator reads `x-decimalPlaces` (and the `Rational` wire shape `{"num","den","dp"}`) to build precision-aware numeric inputs; a form value is a `Rational` under the hood, so its display uses `toDouble`/formatting and its exact value uses the wire codec. |
| [`security.md`](../security.md) | `setWire` performs the untrusted-wire **clamping** (`den == 0 → 1`, out-of-range `dp` → `[0, 18]`, `INT64_MIN` → `-INT64_MAX`). This is the boundary defence that keeps a hostile payload from reaching the UB-prone negation/overflow sites; see the clamping semantics discussion there. |
| [`datetime.md`](datetime.md) | Contrast case for wire-decode policy: the `DateTime` codec is **strict** (rejects malformed input) whereas `Rational::setWire` is **lenient/clamping** (silently repairs it). See [Limitations](#limitations) for why the difference matters. |

## Limitations

- **Fixed-width `int64`, not a bignum — the "safe-looking" operators saturate
  rather than report.** `+`, `-`, and `*` are `noexcept` and hand back a bare
  `Rational`, which reads as "infallible" but means something narrower for
  out-of-envelope inputs: a reduced cross-term past ~2^63 is clamped to
  `±INT64_MAX/1` and logged at `error`, so the value is inexact and the caller
  cannot tell from the return type. This is *not* undefined behaviour. The fallibility is
  inverted — `operator/`, whose only *reported* failure is a trivial
  divisor-is-zero check, returns `std::expected` yet saturates on overflow just
  like the others, while `+`/`-`/`*` report through the log; all four leave
  `checkedAdd`/`checkedSub`/`checkedMul`/`checkedDiv` for callers that must
  branch. See
  [Overflow & value-range envelope](#overflow--value-range-envelope) for the
  `dp` → magnitude table.
- **`setWire` clamps hostile input rather than rejecting it.** `den == 0`
  becomes `1`, an `INT64_MIN` component becomes `-INT64_MAX`, an out-of-range
  `dp` is pulled into `[0, 18]` (only the upper bound can ever fire, since `dp`
  is unsigned and `0` is itself a legal precision). The invariants are always
  restored, but a *corrupt amount silently becomes a specific wrong number* —
  e.g. a payload meant to carry `x/0` lands as `x/1`, a completely different
  value, with no error surfaced. This is deliberate (a `Rational` never
  propagates UB from the wire) but it trades detectability for robustness. It
  is the opposite policy from the strict `DateTime` codec, which rejects
  malformed input outright (cross-ref [`datetime.md`](datetime.md)); a caller
  that needs "reject, don't guess" semantics for amounts must validate before
  decode.
- **`roundToDecimalPlaces` saturates instead of reporting.** Reducing a very
  large value to a fine scale requires scaling by `10^places` first, and a
  scaled form past `int64` clamps to `±INT64_MAX` with an `error` log rather
  than reporting; `checkedRoundToDecimalPlaces` is the reporting form. The
  exact fast path (denominator already divides `10^places`) means this cannot
  fire for a value that is already representable at the target scale, so in
  practice it needs both a large magnitude *and* a genuine reduction.
- **`==` and `<=>` ignore precision, so equality is not substitutability.**
  Comparison is purely value-based on the canonical `(numerator, denominator)`
  pair. Two `Rational`s can therefore satisfy `a == b` while
  `a.toDouble() != b.toDouble()`, because `toDouble()` rounds to each value's
  *own* `decimalPlaces`: e.g. `7/8` tagged `dp = 1` reads `0.9` while the same
  `7/8` tagged `dp = 2` reads `0.88`, yet the two compare equal. Equal values
  are not freely interchangeable in a floating-point context — precision is a
  display property the comparison does not see.
- **Float operands in mixed expressions are lifted at the Rational operand's
  `dp`.** In a mixed expression (`someRational * 3.5`) the float is converted
  via `fromFloat` using the precision of the Rational-family operand
  (`liftPrecision`), which **snaps the literal onto that decimal grid before the
  operation**. A coarse `dp` silently quantises the float: with a `dp = 1`
  Rational, `3.57` is lifted to `36/10` (i.e. `3.6`) before multiplying, so the
  literal you wrote is not the value used. The grid is chosen by the Rational,
  not the float.