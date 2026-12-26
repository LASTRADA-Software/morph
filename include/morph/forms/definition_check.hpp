// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file forms/definition_check.hpp
/// @brief The server's check of a `DefinitionValues` against the definition version it names, and the guard that runs
///        it before the handler.
///
/// The check reads the definition's schema with the forms engine's own reader and runs every submitted value through
/// the engine's decoder and encoder: a value is accepted exactly when a form built from that schema, shown the value,
/// would submit that same value. The client's checks and the server's are therefore one implementation, and the
/// server's is the one that counts. Specified in `docs/spec/forms/definition_values.md`.

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../core/action_refusal.hpp"
#include "definition_values.hpp"
#include "engine/field_model.hpp"
#include "engine/rules.hpp"
#include "engine/values.hpp"
#include "forms.hpp"

namespace morph::forms {

/// @brief Why a `DefinitionValues` is refused. A closed set: the check never reports anything else.
enum class ValuesViolationKind : std::uint8_t {
    IdTooLong,           ///< The definition id is longer than `kMaxDefinitionIdBytes`.
    TooManyFields,       ///< More than `kMaxDefinitionFields` values.
    NameTooLong,         ///< A field name longer than `kMaxDefinitionFieldNameBytes`.
    ValueTooLarge,       ///< A value's text longer than `kMaxDefinitionValueBytes`.
    NestedTooDeep,       ///< A value nesting deeper than `kMaxDefinitionValueDepth`.
    DefinitionMismatch,  ///< The values name a definition version other than the one the action's target is bound to.
    UnknownDefinition,   ///< The source has no such definition, or no such version of it.
    UnreadableDefinition,  ///< The definition's schema does not read, or exceeds the schema limits.
    UnsupportedField,      ///< The definition declares a field the check does not take: its kind, or calculated or
                           ///< read-only.
    UnknownField,          ///< A value names a field the definition version does not declare.
    Required,              ///< A required field has no value.
    Malformed,             ///< A value of the wrong type or shape, or one a form would not submit as given.
    TooPrecise,            ///< A number with more places than the field takes.
    BelowMinimum,          ///< A number below the field's minimum.
    AboveMaximum,          ///< A number above the field's maximum.
    NotAMultiple,          ///< A number that is not a multiple of the field's step.
    NotAnOption,           ///< A value that is not one of the field's options.
    OutOfRange,            ///< A number too large to hold exactly.
    RuleBroken             ///< A rule of the definition (`x-rules`) does not hold for the values.
};

/// @brief The stable name of a violation kind: the last part of its refusal code.
/// @param kind The kind.
/// @return `"idTooLong"`, `"tooManyFields"`, `"nameTooLong"`, `"valueTooLarge"`, `"nestedTooDeep"`,
///         `"definitionMismatch"`, `"unknownDefinition"`, `"unreadableDefinition"`,
///         `"unsupportedField"`, `"unknownField"`, `"required"`, `"malformed"`, `"tooPrecise"`,
///         `"belowMinimum"`, `"aboveMaximum"`, `"notAMultiple"`, `"notAnOption"`, `"outOfRange"` or
///         `"ruleBroken"`.
[[nodiscard]] constexpr std::string_view valuesViolationName(ValuesViolationKind kind) noexcept {
    switch (kind) {
        case ValuesViolationKind::IdTooLong:
            return "idTooLong";
        case ValuesViolationKind::TooManyFields:
            return "tooManyFields";
        case ValuesViolationKind::NameTooLong:
            return "nameTooLong";
        case ValuesViolationKind::ValueTooLarge:
            return "valueTooLarge";
        case ValuesViolationKind::NestedTooDeep:
            return "nestedTooDeep";
        case ValuesViolationKind::DefinitionMismatch:
            return "definitionMismatch";
        case ValuesViolationKind::UnknownDefinition:
            return "unknownDefinition";
        case ValuesViolationKind::UnreadableDefinition:
            return "unreadableDefinition";
        case ValuesViolationKind::UnsupportedField:
            return "unsupportedField";
        case ValuesViolationKind::UnknownField:
            return "unknownField";
        case ValuesViolationKind::Required:
            return "required";
        case ValuesViolationKind::Malformed:
            return "malformed";
        case ValuesViolationKind::TooPrecise:
            return "tooPrecise";
        case ValuesViolationKind::BelowMinimum:
            return "belowMinimum";
        case ValuesViolationKind::AboveMaximum:
            return "aboveMaximum";
        case ValuesViolationKind::NotAMultiple:
            return "notAMultiple";
        case ValuesViolationKind::NotAnOption:
            return "notAnOption";
        case ValuesViolationKind::OutOfRange:
            return "outOfRange";
        case ValuesViolationKind::RuleBroken:
            return "ruleBroken";
        // -Wswitch-default wants a default; every enumerator is listed above.
        default:
            return "malformed";
    }
}

/// @brief One reason a `DefinitionValues` is refused.
struct ValuesViolation {
    /// @brief The reason.
    ValuesViolationKind kind = ValuesViolationKind::Malformed;
    /// @brief The field it concerns; empty for a reason about the whole value (a limit, the definition).
    std::string field;
    /// @brief Member-wise equality.
    /// @param other The other violation.
    /// @return `true` when kind and field match.
    bool operator==(ValuesViolation const& other) const = default;
};

/// @brief Reads a definition's schema into the form model both the form and the server check use, refusing it before
///        it is read when its text is longer than `kMaxDefinitionSchemaBytes`, and after when it declares more than
///        `kMaxDefinitionFields` top-level fields.
/// @param actionType The action the form submits; empty for the server check.
/// @param schemaJson The schema text.
/// @param overlays   The overlays of top-level fields, as `FormModel::fromSchema` takes them.
/// @return The model, or the error naming why the schema does not read.
[[nodiscard]] inline std::expected<FormModel, SchemaError> definitionModel(std::string_view actionType,
                                                                           std::string_view schemaJson,
                                                                           FieldOverlays const& overlays = {}) {
    if (schemaJson.size() > kMaxDefinitionSchemaBytes) {
        return std::unexpected(SchemaError{
            .path = "",
            .message = "the schema is longer than " + std::to_string(kMaxDefinitionSchemaBytes) + " bytes"});
    }
    auto model = FormModel::fromSchema(actionType, schemaJson, overlays);
    if (model && model->fields().size() > kMaxDefinitionFields) {
        return std::unexpected(SchemaError{
            .path = "properties",
            .message = "the schema declares more than " + std::to_string(kMaxDefinitionFields) + " fields"});
    }
    if (model) {
        // The server refuses a longer value, so the form says so at the field.
        model->boundValues(kMaxDefinitionValueBytes);
    }
    return model;
}

namespace detail::definition_check {

/// How deep @p text nests objects and arrays, counting only brackets outside strings; stops counting past @p limit.
[[nodiscard]] inline std::size_t depthOf(std::string_view text, std::size_t limit) noexcept {
    std::size_t depth = 0;
    std::size_t deepest = 0;
    bool inString = false;
    bool escaped = false;
    for (char const chr : text) {
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (chr == '\\') {
                escaped = true;
            } else if (chr == '"') {
                inString = false;
            }
            continue;
        }
        if (chr == '"') {
            inString = true;
        } else if (chr == '{' || chr == '[') {
            deepest = std::max(deepest, ++depth);
            if (deepest > limit) {
                return deepest;
            }
        } else if ((chr == '}' || chr == ']') && depth > 0) {
            --depth;
        }
    }
    return deepest;
}

/// The longest prefix of @p text no longer than @p bytes that ends on a UTF-8 code-point boundary.
[[nodiscard]] inline std::string utf8Prefix(std::string_view text, std::size_t bytes) {
    if (text.size() <= bytes) {
        return std::string{text};
    }
    std::size_t end = bytes;
    while (end > 0 && (static_cast<unsigned char>(text.at(end)) & 0xC0U) == 0x80U) {
        --end;
    }
    return std::string{text.substr(0, end)};
}

/// The violation an engine `FieldError` code names.
[[nodiscard]] inline ValuesViolationKind kindOfFieldError(std::string_view code) noexcept {
    if (code == "too-precise") {
        return ValuesViolationKind::TooPrecise;
    }
    if (code == "below-minimum") {
        return ValuesViolationKind::BelowMinimum;
    }
    if (code == "above-maximum") {
        return ValuesViolationKind::AboveMaximum;
    }
    if (code == "not-a-multiple") {
        return ValuesViolationKind::NotAMultiple;
    }
    if (code == "not-an-option") {
        return ValuesViolationKind::NotAnOption;
    }
    if (code == "out-of-range") {
        return ValuesViolationKind::OutOfRange;
    }
    return ValuesViolationKind::Malformed;
}

/// Whether the check takes a field of @p kind: the kinds whose value the engine encodes without a server call or a
/// nested form.
[[nodiscard]] constexpr bool checkable(FieldKind kind) noexcept {
    switch (kind) {
        case FieldKind::Text:
        case FieldKind::Multiline:
        case FieldKind::Integer:
        case FieldKind::Number:
        case FieldKind::Decimal:
        case FieldKind::Quantity:
        case FieldKind::Boolean:
        case FieldKind::Enum:
        case FieldKind::DateTime:
        case FieldKind::Date:
        case FieldKind::EpochDateTime:
        case FieldKind::EpochDate:
        case FieldKind::Slider:
        case FieldKind::Array:
            return true;
        case FieldKind::Choice:
        case FieldKind::Object:
        case FieldKind::ObjectArray:
        // -Wswitch-default wants a default; every enumerator is listed above.
        default:
            return false;
    }
}

/// Whether @p kind is entered as a number literal, which the encoders read exactly from its text.
[[nodiscard]] constexpr bool numberLiteral(FieldKind kind) noexcept {
    return kind == FieldKind::Integer || kind == FieldKind::Number || kind == FieldKind::Slider;
}

/// Whether @p kind's wire value is a Decimal `{num, den, dp}`, whose spelling is not unique.
[[nodiscard]] constexpr bool exactObject(FieldKind kind) noexcept {
    return kind == FieldKind::Decimal || kind == FieldKind::Quantity;
}

/// The members of a Decimal node `{num, den, dp}`: exactly those three, integers, and a positive `den`.
struct ExactNode {
    std::int64_t num = 0;
    std::int64_t den = 1;
    std::uint64_t dp = 0;
};

/// @p node read as a Decimal node, or `std::nullopt` when it has other keys, a non-integer member or `den <= 0`.
[[nodiscard]] inline std::optional<ExactNode> exactNode(engine::Json const& node) {
    auto const* const object = node.get_if<engine::Json::object_t>();
    if (object == nullptr || object->size() != 3) {
        return std::nullopt;
    }
    auto const integer = [&](std::string_view key) -> std::optional<std::int64_t> {
        engine::Json const* const found = engine::member(node, key);
        if (found == nullptr || found->get_if<double>() != nullptr) {
            return std::nullopt;
        }
        return engine::SchemaReader::signedOf(found);
    };
    auto const num = integer("num");
    auto const den = integer("den");
    auto const places = integer("dp");
    if (!num || !den || !places || *den <= 0 || *places < 0) {
        return std::nullopt;
    }
    return ExactNode{.num = *num, .den = *den, .dp = static_cast<std::uint64_t>(*places)};
}

/// Whether canonical integer text lies outside int64, the range a runtime integer field holds.
[[nodiscard]] inline bool beyondInt64(std::string_view digits) {
    return engine::compareDecimal(digits, "9223372036854775807") == std::strong_ordering::greater ||
           engine::compareDecimal(digits, "-9223372036854775808") == std::strong_ordering::less;
}

/// The draft that states @p sent in @p entry at the unit's own places, or `std::nullopt` when none states it exactly.
[[nodiscard]] inline std::optional<std::string> draftIn(ExactNode const& sent, UnitOption const& entry) {
    std::int64_t den = sent.den;
    std::int64_t num = sent.num;
    // The scaled digits are num * entry.den * scale / (den * entry.num): each factor is reduced against the divisor
    // first, so the product overflows only where the digits do.
    std::int64_t const common = std::gcd(num, den);
    num /= common;
    den /= common;
    for (std::int64_t factor : {entry.den, math::detail::powerOfTen(entry.decimals)}) {
        std::int64_t const shared = std::gcd(factor, den);
        den /= shared;
        factor /= shared;
        if (math::detail::mulOverflows(num, factor)) {
            return std::nullopt;
        }
        num *= factor;
    }
    if (den != 1 || entry.num == 0 || num % entry.num != 0) {
        return std::nullopt;
    }
    num /= entry.num;
    std::string digits = std::to_string(num);
    std::string const sign = digits.starts_with('-') ? "-" : "";
    digits.erase(0, sign.size());
    if (digits.size() <= entry.decimals) {
        digits.insert(0, entry.decimals + 1 - digits.size(), '0');
    }
    if (entry.decimals > 0) {
        digits.insert(digits.size() - entry.decimals, ".");
    }
    return sign + digits;
}

/// Whether what was sent holds the amount encoded again for it, at no more places than the schema gives. A form may
/// show the field at fewer, and then sends those.
[[nodiscard]] inline bool sameAmount(ExactNode const& sent, ExactNode const& back) {
    return sent.dp <= back.dp &&
           math::Rational{math::Numerator{sent.num}, math::Denominator{sent.den}, math::DecimalPlaces{0}} ==
               math::Rational{math::Numerator{back.num}, math::Denominator{back.den}, math::DecimalPlaces{0}};
}

/// The violation of an amount stated exactly in one of the field's units but the first, which is how a form submits
/// what is entered in an alternative unit; nothing at all when no such unit states it.
[[nodiscard]] inline std::optional<std::optional<ValuesViolationKind>> checkInAlternative(
    FieldSpec const& spec, ExactNode const& sent, ValueContext const& context) {
    for (std::size_t unit = 1; unit < spec.units.size(); ++unit) {
        std::optional<std::string> const draft = draftIn(sent, spec.units.at(unit));
        if (!draft) {
            continue;
        }
        Encoding const encoded = encodeScalar(spec, *draft, unit, context);
        if (!encoded.has_value()) {
            continue;
        }
        if (!encoded->has_value()) {
            return std::optional{kindOfFieldError(encoded->error().code)};
        }
        auto const dom = engine::parseJson((*encoded)->json);
        auto const back = dom ? exactNode(*dom) : std::nullopt;
        if (back && sameAmount(sent, *back)) {
            return std::optional<ValuesViolationKind>{};
        }
    }
    return std::nullopt;
}

/// The violation of one submitted value, or `std::nullopt`; a JSON `null` is no value and is never a violation here.
///
/// The value must be the exact text the engine encodes for it, byte for byte, because the handler receives that text:
/// a number literal is encoded from its own digits, any other value from the draft a control would show for it. Only a
/// Decimal node is compared by value, as its spelling is not unique.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per shape of value.
[[nodiscard]] inline std::optional<ValuesViolationKind> checkOne(FieldSpec const& spec, std::string_view text) {
    std::string_view const raw = engine::trim(text);
    auto const given = engine::parseJson(raw);
    if (!given) {
        return ValuesViolationKind::Malformed;
    }
    if (given->is_null()) {
        return std::nullopt;
    }
    ValueContext const context{};
    if (spec.kind == FieldKind::EpochDateTime) {
        // The form reads the wall clock in its own display zone, which the server does not know: the seconds are
        // judged themselves, in the editable years widened by the largest zone offset.
        constexpr std::int64_t kLargestOffset = std::int64_t{14} * 60 * 60;
        auto const seconds = engine::SchemaReader::signedOf(&*given);
        if (!seconds || std::to_string(*seconds) != raw || *seconds < engine::kFirstEditableSecond - kLargestOffset ||
            *seconds > engine::kLastEditableSecond + kLargestOffset) {
            return ValuesViolationKind::Malformed;
        }
        auto const violation = engine::integerBounds(spec, std::string{raw}, context);
        return violation ? std::optional{kindOfFieldError(violation->code)} : std::nullopt;
    }
    std::string draft;
    if (spec.kind == FieldKind::Array && given->is_array() && given->get_array().empty()) {
        // An empty list is a value, though no draft of its own shows it.
        return raw == "[]" ? std::nullopt : std::optional{ValuesViolationKind::Malformed};
    }
    if (spec.kind == FieldKind::Array && spec.itemType == "number" && given->is_array()) {
        // The items' own digits: a double keeps neither a trailing zero nor more than its own places.
        draft = std::string{raw.substr(1, raw.size() - 2)};
    } else if (numberLiteral(spec.kind)) {
        bool const isNumber = given->get_if<double>() != nullptr || given->get_if<std::int64_t>() != nullptr ||
                              given->get_if<std::uint64_t>() != nullptr;
        if (!isNumber) {
            return ValuesViolationKind::Malformed;
        }
        draft = std::string{raw};
    } else {
        draft = decodeScalar(spec, *given, context);
    }
    std::optional<ExactNode> const sent = exactObject(spec.kind) ? exactNode(*given) : std::nullopt;
    if (sent && !(spec.units.empty() || draftIn(*sent, spec.units.front()))) {
        // The canonical unit does not state it at its places: another of the field's units may.
        if (auto const checked = checkInAlternative(spec, *sent, context)) {
            return *checked;
        }
    }
    Encoding encoded = encodeScalar(spec, draft, 0, context);
    if (auto const* const stamp = given->get_if<std::string>(); spec.kind == FieldKind::DateTime && stamp != nullptr) {
        // A draft shows whole seconds. An instant with a part of one is sent back as it was read, so its exact text
        // is accepted beside the one a draft encodes to.
        auto const instant = time::DateTime::fromIso8601(*stamp);
        std::string const exact = instant ? engine::quote(instant->toIso8601()) : std::string{};
        if (encoded.has_value() && encoded->has_value() && exact == raw) {
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access): a value that encoded was read as an instant
            encoded = WireValue{.json = exact, .value = ui::Value{*instant}};
        }
    }
    if (!encoded.has_value()) {
        return ValuesViolationKind::Malformed;
    }
    if (!encoded->has_value()) {
        return kindOfFieldError(encoded->error().code);
    }
    std::string const& literal = (*encoded)->json;
    if (exactObject(spec.kind)) {
        auto const encodedDom = engine::parseJson(literal);
        auto const back = encodedDom ? exactNode(*encodedDom) : std::nullopt;
        if (!sent || !back) {
            return ValuesViolationKind::Malformed;
        }
        return sameAmount(*sent, *back) ? std::nullopt : std::optional{ValuesViolationKind::TooPrecise};
    }
    if (literal != raw) {
        return ValuesViolationKind::Malformed;
    }
    bool const integral =
        spec.kind == FieldKind::Integer || (spec.kind == FieldKind::Slider && spec.jsonType != "number");
    if (integral && beyondInt64(literal)) {
        return ValuesViolationKind::OutOfRange;
    }
    return std::nullopt;
}

/// What a rule reads of each value sent.
[[nodiscard]] inline RuleLookup lookupOf(FormModel const& model, DefinitionFieldValues const& fields) {
    return [&model, &fields](std::string_view name) {
        FieldSpec const* const spec = model.find(name);
        auto const found = fields.find(name);
        if (spec == nullptr || found == fields.end()) {
            return RuleOperand{};
        }
        auto const given = engine::parseJson(engine::trim(found->second.str));
        if (!given || given->is_null()) {
            return RuleOperand{};
        }
        if (auto const sent = exactObject(spec->kind) ? exactNode(*given) : std::nullopt) {
            return RuleOperand{
                .state = RuleOperand::State::Valid,
                .value =
                    ui::Value{ui::Decimal{math::Rational{math::Numerator{sent->num}, math::Denominator{sent->den},
                                                         math::DecimalPlaces{static_cast<std::uint32_t>(sent->dp)}}}}};
        }
        ValueContext const context{};
        std::string const draft = numberLiteral(spec->kind) ? std::string{engine::trim(found->second.str)}
                                                            : decodeScalar(*spec, *given, context);
        Encoding const encoded = encodeScalar(*spec, draft, 0, context);
        if (!encoded.has_value()) {
            return RuleOperand{};
        }
        if (!encoded->has_value()) {
            return RuleOperand{.state = RuleOperand::State::Invalid, .value = {}};
        }
        return RuleOperand{.state = RuleOperand::State::Valid, .value = (*encoded)->value};
    };
}

}  // namespace detail::definition_check

/// @brief The first top-level field of a definition the check, and a form built from it, do not take: a kind outside
///        the closed set, or a calculated (`x-computed`, `x-derived`) or read-only (`x-readonly`) field, whose value
///        nothing on the server would set or protect.
/// @param model The definition's model.
/// @return The field's name, or `std::nullopt` when every field is taken.
[[nodiscard]] inline std::optional<std::string> unsupportedDefinitionField(FormModel const& model) {
    for (FieldSpec const& spec : model.fields()) {
        if (!detail::definition_check::checkable(spec.kind) || spec.computed || spec.derived || spec.readOnly) {
            return spec.name;
        }
    }
    return std::nullopt;
}

/// @brief Checks the limits a `DefinitionValues` must keep, before its source is asked or any value is parsed: the
///        id's length, the field count, and each name's length and value's size and nesting.
/// @param values The values.
/// @return The violations, in that order; empty when every limit holds.
[[nodiscard]] inline std::vector<ValuesViolation> checkDefinitionLimits(DefinitionValues const& values) {
    std::vector<ValuesViolation> violations;
    if (values.definition.size() > kMaxDefinitionIdBytes) {
        violations.push_back({.kind = ValuesViolationKind::IdTooLong, .field = {}});
    }
    if (values.fields.size() > kMaxDefinitionFields) {
        violations.push_back({.kind = ValuesViolationKind::TooManyFields, .field = {}});
        return violations;
    }
    for (auto const& [name, value] : values.fields) {
        if (name.size() > kMaxDefinitionFieldNameBytes) {
            violations.push_back(
                {.kind = ValuesViolationKind::NameTooLong, .field = detail::definition_check::utf8Prefix(name, 32)});
        } else if (value.str.size() > kMaxDefinitionValueBytes) {
            violations.push_back({.kind = ValuesViolationKind::ValueTooLarge, .field = name});
        } else if (detail::definition_check::depthOf(value.str, kMaxDefinitionValueDepth) > kMaxDefinitionValueDepth) {
            violations.push_back({.kind = ValuesViolationKind::NestedTooDeep, .field = name});
        }
    }
    return violations;
}

/// @brief Checks submitted values against a definition's schema text: every value names a field the schema declares,
///        every field required by itself or by a rule has a value, each value is one a form built from the schema
///        would submit, and the definition's rules hold for them together.
///
/// The schema is read by `definitionModel`. A field `unsupportedDefinitionField` names refuses the definition, never
/// a nearest kind. The limits are not checked here; see
/// `checkDefinitionLimits`.
/// @param schemaJson The schema.
/// @param fields     The values, by field name.
/// @return The violations: unreadable or unsupported definition alone, else unknown and invalid values in name order,
///         then required fields without a value in schema order, then a broken rule when nothing else is wrong. Empty
///         when the values pass.
[[nodiscard]] inline std::vector<ValuesViolation> checkValuesAgainst(std::string_view schemaJson,
                                                                     DefinitionFieldValues const& fields) {
    auto const model = definitionModel({}, schemaJson);
    if (!model) {
        return {{.kind = ValuesViolationKind::UnreadableDefinition, .field = {}}};
    }
    if (auto unsupported = unsupportedDefinitionField(*model)) {
        return {{.kind = ValuesViolationKind::UnsupportedField, .field = *std::move(unsupported)}};
    }
    std::vector<ValuesViolation> violations;
    for (auto const& [name, value] : fields) {
        FieldSpec const* const spec = model->find(name);
        if (spec == nullptr) {
            violations.push_back({.kind = ValuesViolationKind::UnknownField, .field = name});
        } else if (auto const kind = detail::definition_check::checkOne(*spec, value.str)) {
            violations.push_back({.kind = *kind, .field = name});
        }
    }
    RuleLookup const lookup = detail::definition_check::lookupOf(*model, fields);
    for (FieldSpec const& spec : model->fields()) {
        if (!spec.required && requiredVerdict(model->rules(), spec.name, lookup) != Tri::True) {
            continue;
        }
        auto const found = fields.find(spec.name);
        if (found == fields.end() || detail::engine::trim(found->second.str) == "null") {
            violations.push_back({.kind = ValuesViolationKind::Required, .field = spec.name});
        }
    }
    if (violations.empty() && gatingVerdict(model->rules(), lookup) == Tri::False) {
        violations.push_back({.kind = ValuesViolationKind::RuleBroken, .field = {}});
    }
    return violations;
}

/// @brief Checks a `DefinitionValues` against the definition version its target is bound to and that version's
///        schema in @p source: the limits first, then the binding, then the lookup, then `checkValuesAgainst`.
/// @param source   The definitions.
/// @param expected The definition version the action's target is bound to; `std::nullopt` when it is bound to none,
///                 which refuses any values.
/// @param values   The values.
/// @return The violations; empty when the values pass.
/// @throws std::exception whatever `source.schema` throws.
[[nodiscard]] inline std::vector<ValuesViolation> checkDefinitionValues(IDefinitionSource const& source,
                                                                        std::optional<DefinitionKey> const& expected,
                                                                        DefinitionValues const& values) {
    if (auto limits = checkDefinitionLimits(values); !limits.empty()) {
        return limits;
    }
    if (!expected || expected->definition != values.definition || expected->version != values.version) {
        return {{.kind = ValuesViolationKind::DefinitionMismatch, .field = {}}};
    }
    std::optional<std::string> const schema = source.schema(values.definition, values.version);
    if (!schema.has_value()) {
        return {{.kind = ValuesViolationKind::UnknownDefinition, .field = {}}};
    }
    return checkValuesAgainst(*schema, values.fields);
}

/// @brief The refusal of an action whose `DefinitionValues` failed its check.
///
/// Its code is `morph.forms.values.` followed by `valuesViolationName`, so a screen words it from its catalogue. Its
/// arguments are `definition`, `version`, and `field` when the violation concerns one field.
class DefinitionValuesRefusal : public model::ActionRefusal {
public:
    /// @brief The refusal of @p violation in @p values.
    /// @param values    The refused values.
    /// @param violation The first violation found.
    DefinitionValuesRefusal(DefinitionValues const& values, ValuesViolation violation)
        : model::ActionRefusal{std::string{"morph.forms.values."} + std::string{valuesViolationName(violation.kind)},
                               argsOf(values, violation), messageOf(values, violation)},
          _violation{std::move(violation)} {}

    /// @brief The violation refused.
    /// @return The violation.
    [[nodiscard]] ValuesViolation const& violation() const noexcept { return _violation; }

private:
    [[nodiscard]] static std::string shortId(DefinitionValues const& values) {
        return values.definition.substr(0, kMaxDefinitionIdBytes);
    }

    [[nodiscard]] static std::vector<model::RefusalArg> argsOf(DefinitionValues const& values,
                                                               ValuesViolation const& violation) {
        std::vector<model::RefusalArg> args{{.name = "definition", .value = shortId(values)},
                                            {.name = "version", .value = std::to_string(values.version)}};
        if (!violation.field.empty()) {
            args.push_back({.name = "field", .value = violation.field});
        }
        return args;
    }

    [[nodiscard]] static std::string messageOf(DefinitionValues const& values, ValuesViolation const& violation) {
        std::string message = "definition values refused (" + std::string{valuesViolationName(violation.kind)} +
                              "): definition `" + shortId(values) + "` version " + std::to_string(values.version);
        if (!violation.field.empty()) {
            message += ", field `" + violation.field + "`";
        }
        return message;
    }

    ValuesViolation _violation;
};

/// @brief Checks the `DefinitionValues` member of @p action against @p source and the definition version its target
///        is bound to, throwing for the first violation found.
///
/// For a guard that checks more than the values: call it from that guard's `check`.
/// @tparam Action A reflectable action with exactly one top-level `DefinitionValues` member.
/// @param source   The definitions of the model the action is addressed to.
/// @param expected The definition version the action's target is bound to, or `std::nullopt` for none.
/// @param action   The action.
/// @throws DefinitionValuesRefusal for the first violation.
/// @throws std::exception whatever `source.schema` throws.
template <typename Action>
void requireDefinitionValues(IDefinitionSource const& source, std::optional<DefinitionKey> const& expected,
                             Action const& action) {
    static_assert(detail::topLevelDefinitionValues<Action>() == 1,
                  "requireDefinitionValues checks an action's one DefinitionValues member; this action has none");
    detail::forEachNamedMember(action, [&]<std::size_t I>(std::string_view, auto const& member) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(member)>, DefinitionValues>) {
            auto violations = checkDefinitionValues(source, expected, member);
            if (!violations.empty()) {
                throw DefinitionValuesRefusal{member, std::move(violations.front())};
            }
        }
    });
}

/// @brief The guard that checks an action's `DefinitionValues` against the addressed model's `definitions()` and the
///        definition version `expectedDefinition(action)` binds its target to.
struct DefinitionValuesGuard {
    /// @brief Checks @p action's values against @p model's definitions and the version its target is bound to.
    /// @tparam Model  A model that `ProvidesDefinitions` and `BindsDefinitions` for @p Action.
    /// @tparam Action The action.
    /// @param model  The model the action is addressed to.
    /// @param action The action.
    /// @throws DefinitionValuesRefusal for the first violation.
    /// @throws std::exception whatever the source's `schema` or the model's `expectedDefinition` throws.
    template <typename Model, typename Action>
        requires ProvidesDefinitions<Model> && BindsDefinitions<Model, Action>
    static void check(Model const& model, Action const& action) {
        requireDefinitionValues(model.definitions(), model.expectedDefinition(action), action);
    }
};

}  // namespace morph::forms
