// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file forms/engine/values.hpp
/// @brief The forms engine's encoders and decoders: a field's draft text to its exact wire
///        literal, a wire value back to the draft a control shows, exact unit conversion, and
///        Choice option rows.
///
/// Specified in `docs/spec/forms/engine.md`, "Values and exactness".

#include <algorithm>
#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../render/i18n.hpp"
#include "../../render/locale_format.hpp"
#include "../../ui/value.hpp"
#include "../../util/datetime.hpp"
#include "../../util/rational.hpp"
#include "detail/text.hpp"
#include "field_model.hpp"
#include "rules.hpp"

namespace morph::forms {

/// @brief Why a draft does not encode: a stable code and the message shown beside the field.
struct FieldError {
    /// @brief One of `malformed`, `too-precise`, `below-minimum`, `above-maximum`, `not-a-multiple`,
    ///        `not-an-option`, `out-of-range`, `incomplete`, `unrepresentable`.
    std::string code;
    /// @brief The message, resolved through the session's translations
    ///        (key `morph.forms.error.` followed by the code), else the English text.
    std::string message;
    /// @brief Member-wise equality.
    /// @param other The other error.
    /// @return `true` when code and message match.
    bool operator==(FieldError const& other) const = default;
};

/// @brief One field's encoded value.
struct WireValue {
    /// @brief The JSON literal the body carries, byte for byte.
    std::string json;
    /// @brief The exact value rules compare, in the expression language's terms: an `int`, a `decimal`, a `bool`,
    ///        a `string` or a `timestamp`; `null` for objects and for a value the language cannot hold exactly
    ///        (an integer beyond int64).
    ui::Value value{};
    /// @brief Member-wise equality.
    /// @param other The other value.
    /// @return `true` when literal and value match.
    bool operator==(WireValue const& other) const = default;
};

/// @brief A draft's encoding: `std::nullopt` when blank, else the value or why it does not encode.
using Encoding = std::optional<std::expected<WireValue, FieldError>>;

/// @brief The session options a value conversion reads.
struct ValueContext {
    /// @brief How numbers are typed and shown. The views must outlive the context.
    render::NumericLocale locale{};
    /// @brief The display zone for date-times, in minutes east of UTC.
    int displayOffsetMinutes = 0;
    /// @brief The host's catalog, for error messages; empty means none.
    render::TranslationProvider translations;
    /// @brief The locale to resolve messages in.
    std::string bcp47 = "en";
};

/// @brief The error for @p code, its message resolved through @p context's translations.
/// @param code    A `FieldError::code`.
/// @param context The session's value context.
/// @return The error.
[[nodiscard]] inline FieldError fieldError(std::string_view code, ValueContext const& context) {
    constexpr std::array<std::pair<std::string_view, std::string_view>, 11> kEnglish{{
        {"malformed", "Not a valid value"},
        {"too-precise", "Too many decimal places"},
        {"below-minimum", "Below the minimum"},
        {"above-maximum", "Above the maximum"},
        {"not-a-multiple", "Not an allowed step"},
        {"not-an-option", "Not one of the options"},
        {"out-of-range", "Too large to send exactly"},
        {"incomplete", "A required part is missing"},
        {"unrepresentable", "Nested too deeply to edit here"},
        {"refused", "Not accepted"},
        {"too-long", "Too long"},
    }};
    std::string_view english = "Not a valid value";
    for (auto const& [known, text] : kEnglish) {
        if (known == code) {
            english = text;
        }
    }
    std::string const key = "morph.forms.error." + std::string{code};
    return FieldError{.code = std::string{code},
                      .message = render::resolveText(context.translations, context.bcp47, std::nullopt, key, english)};
}

namespace detail::engine {

/// @brief The value a JSON literal denotes, for rules: what `ui::valueFromJson` reads, and a number with a fraction
///        as the exact decimal its digits spell (never through a double's value).
/// @param literal The literal.
/// @return The value; `null` for what the expression language cannot hold exactly.
[[nodiscard]] inline ui::Value valueOfLiteral(Json const& literal) {
    if (literal.get_if<double>() != nullptr) {
        auto const text = numberText(literal);
        auto const exact = text ? render::parseDecimal(*text, render::NumericLocale{}) : std::nullopt;
        return exact ? ui::Value{ui::Decimal{*exact}} : ui::Value{};
    }
    auto value = ui::valueFromJson(literal);
    return value ? *std::move(value) : ui::Value{};
}

/// @brief The first day a date input edits, 0000-01-01, in days since the epoch.
inline constexpr std::int64_t kFirstEditableDay =
    std::chrono::sys_days{std::chrono::year{0} / 1 / 1}.time_since_epoch().count();
/// @brief The last day a date input edits, 9999-12-31, in days since the epoch.
inline constexpr std::int64_t kLastEditableDay =
    std::chrono::sys_days{std::chrono::year{9999} / 12 / 31}.time_since_epoch().count();
/// @brief The first second a date-time input edits, 0000-01-01T00:00:00, in seconds since the epoch.
inline constexpr std::int64_t kFirstEditableSecond = kFirstEditableDay * 86'400;
/// @brief The last second a date-time input edits, 9999-12-31T23:59:59, in seconds since the epoch.
inline constexpr std::int64_t kLastEditableSecond = ((kLastEditableDay + 1) * 86'400) - 1;

/// @brief Whether @p instant can be sent: the wire spells an instant with a four-digit year, so it must lie in the
///        years 0000 to 9999 in UTC.
/// @param instant The instant, in UTC.
/// @param context The messages.
/// @return The error for an instant outside that range; none inside it.
[[nodiscard]] inline std::optional<FieldError> instantRangeError(std::chrono::sys_seconds instant,
                                                                 ValueContext const& context) {
    auto const seconds = instant.time_since_epoch().count();
    if (seconds < kFirstEditableSecond) {
        return fieldError("below-minimum", context);
    }
    if (seconds > kLastEditableSecond) {
        return fieldError("above-maximum", context);
    }
    return std::nullopt;
}

/// @brief The `int` canonical integer digits spell.
/// @param digits Canonical integer text.
/// @return The value; `null` beyond int64.
[[nodiscard]] inline ui::Value integerValue(std::string_view digits) {
    auto const exact = render::parseDecimal(digits, render::NumericLocale{});
    return exact && exact->isInteger() ? ui::Value{exact->numerator} : ui::Value{};
}

/// @brief The `decimal` canonical decimal text spells.
/// @param canonical Canonical decimal text.
/// @return The value; `null` beyond what `math::Rational` holds.
[[nodiscard]] inline ui::Value decimalValue(std::string_view canonical) {
    auto const exact = render::parseDecimal(canonical, render::NumericLocale{});
    return exact ? ui::Value{ui::Decimal{*exact}} : ui::Value{};
}

/// @brief Whether @p value is a whole multiple of @p step, exactly.
/// @param value The value.
/// @param step  The step; positive.
/// @return `false` as well when the quotient does not fit `math::Rational`.
[[nodiscard]] inline bool isMultiple(math::Rational const& value, math::Rational const& step) {
    auto const quotient = math::checkedDiv(value, step);
    return quotient.has_value() && quotient->isInteger();
}

/// @brief The canonical text of a Decimal node `{num, den, dp}`, at the node's own places.
/// @param node The node.
/// @return The text, or `std::nullopt` when `num` or `den` is missing, or `den` is zero.
[[nodiscard]] inline std::optional<std::string> decimalObjectText(Json const& node) {
    auto const num = SchemaReader::signedOf(member(node, "num"));
    auto const den = SchemaReader::signedOf(member(node, "den"));
    if (!num || !den || *den == 0) {
        return std::nullopt;
    }
    auto const places = SchemaReader::unsignedOf(member(node, "dp")).value_or(0);
    math::Rational const exact{math::Numerator{*num}, math::Denominator{*den}, math::DecimalPlaces{0}};
    return decimalText(exact, static_cast<std::uint32_t>(std::min<std::uint64_t>(places, math::kMaxDecimalPlaces)));
}

/// @brief A canonical decimal in @p locale's spelling, without grouping — what a control is seeded with.
/// @param canonical Canonical decimal text.
/// @param locale    The display locale.
/// @return The draft text.
[[nodiscard]] inline std::string draftNumber(std::string_view canonical, render::NumericLocale const& locale) {
    render::NumericLocale ungrouped = locale;
    ungrouped.groupSeparator = {};
    return render::formatCanonicalNumber(canonical, ungrouped);
}

/// @brief Checks @p canonical against a field's `minimum`, `maximum` and `multipleOf`.
/// @param spec      The field.
/// @param canonical The value as canonical decimal text.
/// @param context   For the message.
/// @return The violation, or `std::nullopt`.
[[nodiscard]] inline std::optional<FieldError> decimalBounds(FieldSpec const& spec, std::string_view canonical,
                                                             ValueContext const& context) {
    if (spec.minimum && compareDecimal(canonical, *spec.minimum) == std::strong_ordering::less) {
        return fieldError("below-minimum", context);
    }
    if (spec.maximum && compareDecimal(canonical, *spec.maximum) == std::strong_ordering::greater) {
        return fieldError("above-maximum", context);
    }
    if (spec.multipleOf) {
        auto const value = render::parseDecimal(canonical, render::NumericLocale{});
        auto const step = render::parseDecimal(*spec.multipleOf, render::NumericLocale{});
        if (!value || !step || !isMultiple(*value, *step)) {
            return fieldError("not-a-multiple", context);
        }
    }
    return std::nullopt;
}

/// @brief Checks an integer against a field's exact bounds, or its rounded ones where it states none, and its step.
/// @param spec       The field.
/// @param normalised The integer's canonical digits.
/// @param context    For the message.
/// @return The violation, or `std::nullopt`.
[[nodiscard]] inline std::optional<FieldError> integerBounds(FieldSpec const& spec, std::string const& normalised,
                                                             ValueContext const& context) {
    auto const lower = spec.exactMinimum ? spec.exactMinimum : spec.minimum;
    auto const upper = spec.exactMaximum ? spec.exactMaximum : spec.maximum;
    if (lower && compareDecimal(normalised, *lower) == std::strong_ordering::less) {
        return fieldError("below-minimum", context);
    }
    if (upper && compareDecimal(normalised, *upper) == std::strong_ordering::greater) {
        return fieldError("above-maximum", context);
    }
    return spec.multipleOf ? decimalBounds(FieldSpec{.multipleOf = spec.multipleOf}, normalised, context)
                           : std::nullopt;
}

/// @brief Encodes an integer draft.
/// @param spec    The field.
/// @param text    The trimmed draft.
/// @param context For messages.
/// @return The encoding.
[[nodiscard]] inline Encoding encodeInteger(FieldSpec const& spec, std::string_view text,
                                            ValueContext const& context) {
    if (!isCanonicalInteger(text)) {
        return std::unexpected(fieldError("malformed", context));
    }
    std::string const normalised = stripLeadingZeros(text);
    if (auto const violation = integerBounds(spec, normalised, context)) {
        return std::unexpected(*violation);
    }
    return WireValue{.json = normalised, .value = integerValue(normalised)};
}

/// @brief Encodes a plain JSON number draft.
/// @param spec    The field.
/// @param text    The trimmed draft.
/// @param context The locale and messages.
/// @param places  The field's places when a record gives it its own; they bound the accepted fraction digits in place
///                of `spec.displayDecimals`.
/// @return The encoding.
[[nodiscard]] inline Encoding encodeNumber(FieldSpec const& spec, std::string_view text, ValueContext const& context,
                                           std::optional<std::uint32_t> places = std::nullopt) {
    auto const canonical = render::normalizeLocaleNumber(text, context.locale);
    if (!canonical || !isCanonicalDecimal(*canonical)) {
        return std::unexpected(fieldError("malformed", context));
    }
    auto const dot = canonical->find('.');
    std::size_t const typed = dot == std::string::npos ? 0 : canonical->size() - dot - 1;
    auto const allowed = places ? places : spec.displayDecimals;
    if (allowed && typed > *allowed) {
        return std::unexpected(fieldError("too-precise", context));
    }
    if (auto const violation = decimalBounds(spec, *canonical, context)) {
        return std::unexpected(*violation);
    }
    std::string const literal = stripLeadingZeros(*canonical);
    return WireValue{.json = literal, .value = decimalValue(literal)};
}

/// @brief Encodes a Decimal or Quantity draft typed in `spec.units[unit]` as the exact
///        `{num, den, dp}` in the canonical unit, unreduced: the scaled digits times the unit's
///        numerator over `10^decimals` times its denominator.
/// @param spec    The field.
/// @param text    The trimmed draft.
/// @param unit    Index into `spec.units`.
/// @param context The locale and messages.
/// @param places  The field's places when a record gives it its own: what `x-decimalPlaces` means, so the canonical
///                unit's entry places and the wire `dp`. A draft typed in another unit keeps that unit's places.
/// @return The encoding.
[[nodiscard]] inline Encoding encodeExact(FieldSpec const& spec, std::string_view text, std::size_t unit,
                                          ValueContext const& context,
                                          std::optional<std::uint32_t> places = std::nullopt) {
    UnitOption const fallback{
        .id = spec.unitAscii, .display = spec.unit, .decimals = spec.decimalPlaces.value_or(0), .num = 1, .den = 1};
    UnitOption entry = unit < spec.units.size() ? spec.units.at(unit) : fallback;
    std::optional<std::uint32_t> const own =
        places.has_value() ? std::optional<std::uint32_t>{std::min(*places, math::kMaxDecimalPlaces)} : std::nullopt;
    if (own.has_value() && (unit == 0 || unit >= spec.units.size())) {
        entry.decimals = *own;
    }
    auto const canonical = render::normalizeLocaleNumber(text, context.locale);
    if (!canonical || !isCanonicalDecimal(*canonical)) {
        return std::unexpected(fieldError("malformed", context));
    }
    auto const dot = canonical->find('.');
    std::size_t const typedPlaces = dot == std::string::npos ? 0 : canonical->size() - dot - 1;
    if (typedPlaces > entry.decimals) {
        return std::unexpected(fieldError("too-precise", context));
    }
    auto const typed = render::parseDecimal(*canonical, render::NumericLocale{}, entry.decimals);
    std::int64_t const scale = math::detail::powerOfTen(entry.decimals);
    if (!typed || scale == 0) {
        return std::unexpected(fieldError("out-of-range", context));
    }
    std::int64_t const factor = scale / typed->denominator;
    if (math::detail::mulOverflows(typed->numerator, factor)) {
        return std::unexpected(fieldError("out-of-range", context));
    }
    std::int64_t const scaled = typed->numerator * factor;
    if (math::detail::mulOverflows(scaled, entry.num) || math::detail::mulOverflows(scale, entry.den)) {
        return std::unexpected(fieldError("out-of-range", context));
    }
    std::int64_t const num = scaled * entry.num;
    std::int64_t const den = scale * entry.den;
    std::uint32_t const canonDp = own.value_or(spec.decimalPlaces.value_or(0));
    math::Rational const value{math::Numerator{num}, math::Denominator{den}, math::DecimalPlaces{canonDp}};
    if (spec.minimum && compareRationalToDecimal(value, *spec.minimum) == std::strong_ordering::less) {
        return std::unexpected(fieldError("below-minimum", context));
    }
    if (spec.maximum && compareRationalToDecimal(value, *spec.maximum) == std::strong_ordering::greater) {
        return std::unexpected(fieldError("above-maximum", context));
    }
    if (spec.instanceMinimum && value < *spec.instanceMinimum) {
        return std::unexpected(fieldError("below-minimum", context));
    }
    if (spec.instanceMaximum && value > *spec.instanceMaximum) {
        return std::unexpected(fieldError("above-maximum", context));
    }
    if (spec.multipleOf) {
        auto const step = render::parseDecimal(*spec.multipleOf, render::NumericLocale{});
        if (!step || !isMultiple(value, *step)) {
            return std::unexpected(fieldError("not-a-multiple", context));
        }
    }
    std::string const json = R"({"num":)" + std::to_string(num) + R"(,"den":)" + std::to_string(den) + R"(,"dp":)" +
                             std::to_string(canonDp) + "}";
    return WireValue{.json = json, .value = ui::Value{ui::Decimal{value}}};
}

/// @brief Whether an Array's items are numbers.
/// @param spec The field.
/// @return `true` for `integer` and `number` items.
[[nodiscard]] inline bool numericItems(FieldSpec const& spec) noexcept {
    return spec.itemType == "integer" || spec.itemType == "number";
}

/// @brief Whether an Array's items are text, which a draft may protect with double quotes.
/// @param spec The field.
/// @return `true` unless the items are numbers or booleans.
[[nodiscard]] inline bool textItems(FieldSpec const& spec) noexcept {
    return !numericItems(spec) && spec.itemType != "boolean";
}

/// @brief The character between an Array draft's items: a semicolon for numeric items when the locale's decimal
///        separator is a comma, so that a decimal is never split into two items; a comma otherwise.
/// @param spec   The field.
/// @param locale The display locale.
/// @return `;` or `,`.
[[nodiscard]] inline char listSeparator(FieldSpec const& spec, render::NumericLocale const& locale) noexcept {
    return numericItems(spec) && locale.decimalSeparator == "," ? ';' : ',';
}

/// @brief One item of an Array draft.
struct DraftItem {
    /// @brief The item's text: trimmed, or for a quoted item the text between the quotes with `""` read as `"`.
    std::string text;
    /// @brief Whether the item was quoted; a quoted item is kept even when empty.
    bool quoted = false;
};

/// @brief Splits an Array draft into its items at @p separator. With @p quoting, an item that starts with `"` runs to
///        the matching `"` (a doubled `""` inside is one quote), so it may hold the separator, padding or nothing.
/// @param text      The draft.
/// @param separator The character between items.
/// @param quoting   Whether items may be quoted.
/// @return The items, blank unquoted ones dropped; `std::nullopt` for an unterminated quote or text after one.
[[nodiscard]] inline std::optional<std::vector<DraftItem>> splitDraftItems(std::string_view text, char separator,
                                                                           bool quoting) {
    constexpr std::string_view kSpace = " \t\r\n\f\v";
    std::vector<DraftItem> items;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t const first = std::min(text.find_first_not_of(kSpace, start), text.size());
        if (quoting && first < text.size() && text.at(first) == '"') {
            DraftItem item{.text = {}, .quoted = true};
            std::size_t pos = first + 1;
            bool closed = false;
            while (pos < text.size()) {
                char const chr = text.at(pos);
                ++pos;
                if (chr != '"') {
                    item.text += chr;
                } else if (pos < text.size() && text.at(pos) == '"') {
                    item.text += '"';
                    ++pos;
                } else {
                    closed = true;
                    break;
                }
            }
            pos = std::min(text.find_first_not_of(kSpace, pos), text.size());
            if (!closed || (pos < text.size() && text.at(pos) != separator)) {
                return std::nullopt;
            }
            items.push_back(std::move(item));
            start = pos + 1;
            continue;
        }
        auto const end = text.find(separator, start);
        std::string_view const item =
            trim(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (!item.empty()) {
            items.push_back(DraftItem{.text = std::string{item}, .quoted = false});
        }
        start = end == std::string_view::npos ? text.size() + 1 : end + 1;
    }
    return items;
}

/// @brief A text item as an Array draft shows it: as itself, or in double quotes (a quote inside doubled) when it is
///        empty, holds @p separator, starts with a quote, or has padding a bare item would lose.
/// @param item      The item's text.
/// @param separator The character between items.
/// @return The item's draft text.
[[nodiscard]] inline std::string draftItem(std::string_view item, char separator) {
    bool const bare = !item.empty() && !item.contains(separator) && !item.starts_with('"') && trim(item) == item;
    if (bare) {
        return std::string{item};
    }
    std::string out = "\"";
    for (char const chr : item) {
        out += chr == '"' ? std::string_view{"\"\""} : std::string_view{&chr, 1};
    }
    out += '"';
    return out;
}

/// @brief Encodes one item of an Array draft by the item type, and holds it to the items' bounds and options.
/// @param spec      The field.
/// @param text      The item's text.
/// @param ungrouped The locale's number format without grouping.
/// @param context   The locale, and messages.
/// @return The item's JSON, or why it is refused.
[[nodiscard]] inline std::expected<std::string, FieldError> encodeArrayItem(FieldSpec const& spec,
                                                                            std::string const& text,
                                                                            render::NumericLocale const& ungrouped,
                                                                            ValueContext const& context) {
    std::string literal;
    if (spec.itemType == "integer") {
        if (!isCanonicalInteger(text)) {
            return std::unexpected(fieldError("malformed", context));
        }
        literal = stripLeadingZeros(text);
    } else if (spec.itemType == "number") {
        auto const canonical = render::normalizeLocaleNumber(text, ungrouped);
        if (!canonical || !isCanonicalDecimal(*canonical)) {
            return std::unexpected(fieldError("malformed", context));
        }
        literal = stripLeadingZeros(*canonical);
    } else if (spec.itemType == "boolean") {
        if (text != "true" && text != "false") {
            return std::unexpected(fieldError("malformed", context));
        }
        literal = text;
    } else {
        literal = quote(text);
    }
    if (spec.itemType == "integer" || spec.itemType == "number") {
        FieldSpec const bounds{.minimum = spec.itemMinimum, .maximum = spec.itemMaximum};
        if (auto const violation = decimalBounds(bounds, literal, context)) {
            return std::unexpected(*violation);
        }
    }
    if (!spec.itemOptions.empty() && !std::ranges::contains(spec.itemOptions, literal, &ChoiceOption::valueJson)) {
        return std::unexpected(fieldError("not-an-option", context));
    }
    return literal;
}

/// @brief Encodes an Array draft by the item type: items separated by `listSeparator`, numbers in the locale without
///        grouping, text items optionally in double quotes.
/// @param spec    The field.
/// @param text    The trimmed draft.
/// @param context The locale, and messages.
/// @return The encoding; blank unquoted items are dropped, so `" , "` is `[]`.
[[nodiscard]] inline Encoding encodeArray(FieldSpec const& spec, std::string_view text, ValueContext const& context) {
    auto const items = splitDraftItems(text, listSeparator(spec, context.locale), textItems(spec));
    if (!items) {
        return std::unexpected(fieldError("malformed", context));
    }
    render::NumericLocale ungrouped = context.locale;
    ungrouped.groupSeparator = {};
    if (spec.maxItems && items->size() > *spec.maxItems && !spec.computed && !spec.derived) {
        return std::unexpected(fieldError("too-long", context));
    }
    std::string json = "[";
    for (DraftItem const& item : *items) {
        auto const literal = encodeArrayItem(spec, item.text, ungrouped, context);
        if (!literal) {
            return std::unexpected(literal.error());
        }
        json += (json.size() == 1 ? "" : ",") + *literal;
    }
    json += ']';
    auto const parsed = parseJson(json);
    return WireValue{.json = json, .value = parsed ? valueOfLiteral(*parsed) : ui::Value{}};
}

}  // namespace detail::engine

/// @brief Encodes one scalar field's draft (every kind but `Object` and `ObjectArray`).
///
/// The draft is trimmed first. Blank is `std::nullopt` — except a required Boolean, which encodes
/// `false`: an unchecked box is an answer, and a required box always shows one.
/// @param spec    The field.
/// @param draft   What the user typed, or what a control holds (an option's `valueJson`, `true`/`false`).
/// @param unit    For a Decimal or Quantity, the index into `spec.units` the draft is typed in.
/// @param context The locale, display zone and translations.
/// @param places  For a Number, Decimal or Quantity, the field's places when a record gives it its own (see
///                `encodeExact`).
/// @return The encoding.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per kind.
[[nodiscard]] inline Encoding encodeScalar(FieldSpec const& spec, std::string_view draft, std::size_t unit,
                                           ValueContext const& context,
                                           std::optional<std::uint32_t> places = std::nullopt) {
    using namespace detail::engine;
    std::string_view const text = trim(draft);
    if (text.empty()) {
        if (spec.kind == FieldKind::Boolean && spec.required) {
            return WireValue{.json = "false", .value = ui::Value{false}};
        }
        return std::nullopt;
    }
    switch (spec.kind) {
        case FieldKind::Text:
        case FieldKind::Multiline:
            return WireValue{.json = quote(text), .value = ui::Value{std::string{text}}};
        case FieldKind::Date:
            if (!isIsoDate(text)) {
                return std::unexpected(fieldError("malformed", context));
            }
            return WireValue{.json = quote(text), .value = ui::Value{std::string{text}}};
        case FieldKind::DateTime: {
            // A draft ending in `Z` is already UTC: how a value the display zone cannot show in the years 0000 to
            // 9999 is loaded (see `decodeScalar`), so it is sent back unchanged.
            std::optional<std::chrono::sys_seconds> inUtc;
            if (auto const wall = parseWallClock(text)) {
                inUtc = *wall - std::chrono::minutes{context.displayOffsetMinutes};
            } else if (text.ends_with('Z')) {
                inUtc = parseWallClock(text.substr(0, text.size() - 1));
            }
            if (!inUtc) {
                return std::unexpected(fieldError("malformed", context));
            }
            if (auto const range = instantRangeError(*inUtc, context)) {
                return std::unexpected(*range);
            }
            std::string const utc = formatUtc(*inUtc);
            auto const instant = time::DateTime::fromIso8601(utc);
            return WireValue{.json = quote(utc), .value = instant ? ui::Value{*instant} : ui::Value{}};
        }
        case FieldKind::EpochDateTime: {
            auto const wall = parseWallClock(text);
            if (!wall) {
                return std::unexpected(fieldError("malformed", context));
            }
            auto const seconds =
                (*wall - std::chrono::minutes{context.displayOffsetMinutes}).time_since_epoch().count();
            if (auto const violation = integerBounds(spec, std::to_string(seconds), context)) {
                return std::unexpected(*violation);
            }
            return WireValue{.json = std::to_string(seconds), .value = ui::Value{static_cast<std::int64_t>(seconds)}};
        }
        case FieldKind::EpochDate: {
            if (!isIsoDate(text)) {
                return std::unexpected(fieldError("malformed", context));
            }
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access): an ISO date at midnight always reads.
            std::chrono::sys_seconds const midnight = parseWallClock(std::string{text} + "T00:00").value();
            auto const days = std::chrono::floor<std::chrono::days>(midnight).time_since_epoch().count();
            if (auto const violation = integerBounds(spec, std::to_string(days), context)) {
                return std::unexpected(*violation);
            }
            return WireValue{.json = std::to_string(days), .value = ui::Value{static_cast<std::int64_t>(days)}};
        }
        case FieldKind::Boolean:
            if (text == "true" || text == "false") {
                return WireValue{.json = std::string{text}, .value = ui::Value{text == "true"}};
            }
            return std::unexpected(fieldError("malformed", context));
        case FieldKind::Enum: {
            auto const found = std::ranges::find(spec.enumOptions, text, &ChoiceOption::valueJson);
            if (found == spec.enumOptions.end()) {
                return std::unexpected(fieldError("not-an-option", context));
            }
            auto const literal = parseJson(text);
            return WireValue{.json = std::string{text}, .value = literal ? valueOfLiteral(*literal) : ui::Value{}};
        }
        case FieldKind::Choice: {
            auto const literal = parseJson(text);
            if (!literal || literal->is_object() || literal->is_array() || literal->is_null()) {
                return std::unexpected(fieldError("malformed", context));
            }
            return WireValue{.json = std::string{text}, .value = valueOfLiteral(*literal)};
        }
        case FieldKind::Integer:
            return encodeInteger(spec, text, context);
        case FieldKind::Slider: {
            // A slider's control writes and loads its draft in canonical spelling, whatever the locale: read it so,
            // or `1.125` reads as a group in a comma-decimal locale.
            ValueContext canonical = context;
            canonical.locale = render::NumericLocale{};
            return spec.jsonType == "number" ? encodeNumber(spec, text, canonical)
                                             : encodeInteger(spec, text, canonical);
        }
        case FieldKind::Number:
            return encodeNumber(spec, text, context, places);
        case FieldKind::Decimal:
        case FieldKind::Quantity:
            return encodeExact(spec, text, unit, context, places);
        case FieldKind::Array:
            return encodeArray(spec, text, context);
        case FieldKind::Object:
        case FieldKind::ObjectArray:
        default:
            return std::unexpected(fieldError("unrepresentable", context));
    }
}

/// @brief The draft a control shows for the wire value @p value — the inverse of `encodeScalar`,
///        so encoding the result re-encodes @p value (numbers in the display locale, without
///        grouping; instants in the display zone).
/// @param spec    The field.
/// @param value   The wire value (JSON null, a mismatched shape and an epoch count outside the years 0000 to 9999
///                in the display zone decode to blank).
/// @param context The locale and display zone.
/// @param places  For a Number, Decimal or Quantity, the field's places when a record gives it its own (see
///                `encodeExact`); the value is shown at them rather than at the schema's, so what is loaded is what is
///                accepted.
/// @param unit    For a Quantity, the index into `spec.units` the draft is shown in. The exact wire value is
///                converted to that unit and rounded once, half away from zero, to the unit's own places.
/// @return The draft text.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per kind.
[[nodiscard]] inline std::string decodeScalar(FieldSpec const& spec, detail::engine::Json const& value,
                                              ValueContext const& context,
                                              std::optional<std::uint32_t> places = std::nullopt,
                                              std::size_t unit = 0) {
    using namespace detail::engine;
    if (value.is_null()) {
        return {};
    }
    switch (spec.kind) {
        case FieldKind::Text:
        case FieldKind::Multiline:
        case FieldKind::Date: {
            auto const* const text = value.get_if<std::string>();
            return text == nullptr ? std::string{} : *text;
        }
        case FieldKind::DateTime: {
            auto const* const text = value.get_if<std::string>();
            auto const instant = text == nullptr ? std::nullopt : parseInstant(*text);
            if (!instant || instantRangeError(*instant, context)) {
                return {};
            }
            auto const shown = *instant + std::chrono::minutes{context.displayOffsetMinutes};
            // Past the years 0000 to 9999 in the display zone (`9999-12-31T23:59:59Z` east of UTC), the wall clock
            // has no four-digit spelling: the draft is the UTC instant itself, which the encoder sends back as it is.
            if (instantRangeError(shown, context)) {
                return formatUtc(*instant);
            }
            return formatWallClock(shown);
        }
        case FieldKind::EpochDateTime:
        case FieldKind::EpochDate: {
            auto const count = SchemaReader::signedOf(&value);
            if (!count || value.get_if<double>() != nullptr) {
                return {};
            }
            if (spec.kind == FieldKind::EpochDate) {
                if (*count < kFirstEditableDay || *count > kLastEditableDay) {
                    return {};
                }
                std::chrono::days const days{static_cast<std::chrono::days::rep>(*count)};
                return formatWallClock(std::chrono::sys_seconds{days}).substr(0, 10);
            }
            // The range is the wall clock's in the display zone; the offset is minutes in an `int`, so the shifted
            // bounds stay far inside int64.
            std::int64_t const offset = std::int64_t{context.displayOffsetMinutes} * 60;
            if (*count < kFirstEditableSecond - offset || *count > kLastEditableSecond - offset) {
                return {};
            }
            return formatWallClock(std::chrono::sys_seconds{std::chrono::seconds{*count + offset}});
        }
        case FieldKind::Boolean: {
            auto const* const flag = value.get_if<bool>();
            if (flag == nullptr) {
                return {};
            }
            return *flag ? "true" : "false";
        }
        case FieldKind::Enum:
        case FieldKind::Choice:
            return toJson(value);
        case FieldKind::Integer:
        case FieldKind::Slider:
            return numberText(value).value_or(std::string{});
        case FieldKind::Number: {
            // A Number field's own value is a Decimal `{num, den, dp}`, so a loaded value arrives in that shape too,
            // shown at the places the Decimal itself carries.
            auto canonical = value.is_object() ? decimalObjectText(value) : numberText(value);
            if (!canonical) {
                return {};
            }
            if (auto const padTo = places ? places : spec.displayDecimals) {
                auto const dot = canonical->find('.');
                std::size_t const have = dot == std::string::npos ? 0 : canonical->size() - dot - 1;
                if (have < *padTo) {
                    if (dot == std::string::npos) {
                        *canonical += '.';
                    }
                    canonical->append(*padTo - have, '0');
                }
            }
            return draftNumber(*canonical, context.locale);
        }
        case FieldKind::Decimal:
        case FieldKind::Quantity: {
            auto const num = SchemaReader::signedOf(member(value, "num"));
            auto const den = SchemaReader::signedOf(member(value, "den"));
            if (!num || !den || *den == 0) {
                return {};
            }
            math::Rational const exact{math::Numerator{*num}, math::Denominator{*den}, math::DecimalPlaces{0}};
            if (unit != 0 && unit < spec.units.size()) {
                UnitOption const& target = spec.units.at(unit);
                if (target.num == 0) {
                    return {};
                }
                math::Rational const fromCanonical{math::Numerator{target.den}, math::Denominator{target.num},
                                                   math::DecimalPlaces{0}};
                auto const converted = math::checkedMul(exact, fromCanonical);
                return converted ? draftNumber(decimalText(*converted, target.decimals), context.locale)
                                 : std::string{};
            }
            std::uint32_t const shown =
                places.has_value() ? std::min(*places, math::kMaxDecimalPlaces) : spec.decimalPlaces.value_or(0);
            return draftNumber(decimalText(exact, shown), context.locale);
        }
        case FieldKind::Array: {
            if (!value.is_array()) {
                return {};
            }
            char const separator = listSeparator(spec, context.locale);
            std::string out;
            bool first = true;
            for (Json const& item : value.get_array()) {
                std::string text;
                if (auto const canonical = numberText(item); canonical && spec.itemType == "number") {
                    text = draftNumber(*canonical, context.locale);
                } else if (textItems(spec)) {
                    text = draftItem(displayText(item), separator);
                } else {
                    text = displayText(item);
                }
                if (!first) {
                    out += separator;
                    out += ' ';
                }
                out += text;
                first = false;
            }
            return out;
        }
        case FieldKind::Object:
        case FieldKind::ObjectArray:
        default:
            return {};
    }
}

/// @brief Converts a draft from one unit to another exactly, rounding half away from zero to
///        the target unit's decimals.
/// @param draft  The draft, in @p locale's spelling.
/// @param from   The unit it is typed in.
/// @param target The unit to convert to.
/// @param locale The display locale (the result is grouped in it).
/// @return The converted draft, or `std::nullopt` when the draft is not a number or the
///         conversion leaves the exact range.
[[nodiscard]] inline std::optional<std::string> convertDraft(std::string_view draft, UnitOption const& from,
                                                             UnitOption const& target,
                                                             render::NumericLocale const& locale) {
    auto const typed = render::parseDecimal(detail::engine::trim(draft), locale);
    if (!typed || from.den == 0 || target.num == 0) {
        return std::nullopt;
    }
    math::Rational const toCanonical{math::Numerator{from.num}, math::Denominator{from.den}, math::DecimalPlaces{0}};
    math::Rational const fromCanonical{math::Numerator{target.den}, math::Denominator{target.num},
                                       math::DecimalPlaces{0}};
    auto const canonical = math::checkedMul(*typed, toCanonical);
    auto const converted = canonical ? math::checkedMul(*canonical, fromCanonical) : canonical;
    if (!converted) {
        return std::nullopt;
    }
    return render::formatCanonicalNumber(detail::engine::decimalText(*converted, target.decimals), locale);
}

/// @brief The options an options action's reply carries: the reply itself when it is an array,
///        else its first array-valued member; rows without the value member are skipped.
/// @param reply The reply JSON.
/// @param spec  Which row members are value and label.
/// @return The options; empty for a reply that is not JSON or has no rows.
[[nodiscard]] inline std::vector<ChoiceOption> parseOptions(std::string_view reply, ChoiceSpec const& spec) {
    using namespace detail::engine;
    std::vector<ChoiceOption> options{};
    auto const dom = parseJson(reply);
    if (!dom) {
        return options;
    }
    Json const* rows = dom->is_array() ? &*dom : nullptr;
    if (rows == nullptr && dom->is_object()) {
        for (auto const& [key, candidate] : dom->get_object()) {
            if (candidate.is_array()) {
                rows = &candidate;
                break;
            }
        }
    }
    if (rows == nullptr) {
        return options;
    }
    for (Json const& row : rows->get_array()) {
        Json const* const value = member(row, spec.valueField);
        if (value == nullptr) {
            continue;
        }
        Json const* const label = member(row, spec.labelField);
        options.push_back(
            ChoiceOption{.valueJson = toJson(*value), .label = displayText(label != nullptr ? *label : *value)});
    }
    return options;
}

namespace detail::engine {

/// @brief What the `errors` member of a reply refuses.
/// @param reply   The reply.
/// @param context For the general sentence of an error with no text.
/// @return The first field's message, or `std::nullopt` for a reply that refuses nothing.
[[nodiscard]] inline std::optional<std::string> refusalIn(std::string_view reply, ValueContext const& context) {
    auto const dom = parseJson(reply);
    Json const* const errors = dom ? member(*dom, "errors") : nullptr;
    if (errors == nullptr || !errors->is_object()) {
        return std::nullopt;
    }
    for (auto const& [path, entry] : errors->get_object()) {
        Json const* first = &entry;
        if (entry.is_array()) {
            first = entry.get_array().empty() ? nullptr : &entry.get_array().front();
        }
        if (first != nullptr && first->is_string()) {
            std::string const& text = first->get_string();
            return text.empty() ? fieldError("refused", context).message : text;
        }
    }
    return std::nullopt;
}

}  // namespace detail::engine

/// @brief The placeholder a control shows when the schema declares none.
/// @param spec   The field.
/// @param locale The display locale, which decides an Array's separator.
/// @return `x-placeholder` when declared; else `0.000…` for a Decimal or Quantity (at least one
///         place), `0` for an integer, the declared precision for a Number, a hint naming the
///         separator for an Array, and empty otherwise.
[[nodiscard]] inline std::string defaultPlaceholder(FieldSpec const& spec, render::NumericLocale const& locale = {}) {
    if (!spec.placeholder.empty()) {
        return spec.placeholder;
    }
    switch (spec.kind) {
        case FieldKind::Decimal:
        case FieldKind::Quantity:
            return detail::engine::draftNumber(
                "0." + std::string(std::max<std::uint32_t>(1, spec.decimalPlaces.value_or(0)), '0'), locale);
        case FieldKind::Integer:
        case FieldKind::Slider:
            return "0";
        case FieldKind::Number:
            if (!spec.displayDecimals) {
                return {};
            }
            return detail::engine::draftNumber(
                *spec.displayDecimals == 0 ? std::string{"0"} : "0." + std::string(*spec.displayDecimals, '0'),
                locale);
        case FieldKind::Array:
            return detail::engine::listSeparator(spec, locale) == ';' ? "semicolon-separated (e.g. 1,5; 2; 3)"
                                                                      : "comma-separated (e.g. red, green, blue)";
        case FieldKind::Text:
        case FieldKind::Multiline:
        case FieldKind::Boolean:
        case FieldKind::Enum:
        case FieldKind::Choice:
        case FieldKind::DateTime:
        case FieldKind::Date:
        case FieldKind::EpochDateTime:
        case FieldKind::EpochDate:
        case FieldKind::Object:
        case FieldKind::ObjectArray:
        default:
            return {};
    }
}

}  // namespace morph::forms
