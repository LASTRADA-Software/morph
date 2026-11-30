// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file forms/schema_compare.hpp
/// @brief Classifies the difference between two schemas of one type as additive or breaking.
///
/// An application that keeps documents or saved layouts written against a schema checks, in its own tests, that the
/// schema its code now generates still reads what the last released one described. The walk follows what
/// `schemaJson` emits (`properties`, `required`, `items`, `anyOf` with `null`, `oneOf` of constants, `$ref` into
/// `$defs`) and knows morph's own keywords; see `docs/spec/forms/forms.md`, "Comparing schemas".

#include <cstdint>
#include <expected>
#include <morph/export.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace morph::forms {

/// @brief Which way a schema faces, which decides what a change breaks.
enum class SchemaDirection : std::uint8_t {
    Input,   ///< What callers send, such as an action's payload: a change breaks callers that send old payloads.
    Output,  ///< What consumers read and keep, such as a result row: a change breaks readers of old data.
};

/// @brief What kind of change one difference is.
enum class SchemaChangeKind : std::uint8_t {
    Added,         ///< An optional property appeared.
    Removed,       ///< A property disappeared.
    Retyped,       ///< The type, an item type or a unit dimension changed.
    NowRequired,   ///< A property is required that was not (including one that is new and required).
    NowOptional,   ///< A required property is optional.
    Narrowed,      ///< Fewer values are accepted: a value or null removed, a bound tightened, a precision lowered.
    Widened,       ///< More values are accepted: a value or null added, a bound loosened, a precision raised.
    Unclassified,  ///< A keyword the comparison does not know changed; counted as breaking in both directions.
};

/// @brief One difference between two schemas.
struct SchemaChange {
    /// @brief What changed.
    SchemaChangeKind kind;
    /// @brief The path of property names from the root, with `items` for an array's elements: `/results/items/value`.
    ///        A union's alternative is `/<oneOf or anyOf>/<title>`, or its index when the alternatives have no titles.
    ///        Empty for the root itself.
    std::string pointer;
    /// @brief A sentence-fragment saying what changed, such as `enum value "draft" removed`.
    std::string detail;
    /// @brief Whether the change breaks a user of the schema, in the direction that was compared.
    bool breaking;
};

/// @brief Compares two schemas of one type and lists what differs.
///
/// Every `$ref` is resolved before comparing, and a `$ref`'s text and the `$defs` keys never count, so a type that
/// moved between inline and `$defs` reports nothing. Each `$ref` is followed once along a path, so a recursive type
/// terminates, and a definition reached by several paths is compared once: its changes are reported under the first
/// path that reached it. Presentation keywords (`title`, `x-order`, `x-widget`, ...) never count. A keyword the
/// comparison does not classify is reported as `Unclassified` and breaking, naming the keyword in its `detail`.
/// @param oldSchema The earlier schema, as `schemaJson<T>()` wrote it.
/// @param newSchema The current schema.
/// @param direction Which way the schema faces.
/// @return The differences in schema order, empty when there are none; or why a schema could not be compared (not
///         JSON, or not an object schema).
[[nodiscard]] MORPH_API std::expected<std::vector<SchemaChange>, std::string> compareSchemas(
    std::string_view oldSchema, std::string_view newSchema, SchemaDirection direction);

/// @brief Whether `compareSchemas` classifies a schema keyword, as counted or as ignored.
///
/// An application's test can walk the schemas it generates and assert that every keyword is classified, so a keyword
/// a later morph writes is noticed when the library is upgraded rather than when a saved document breaks.
/// @param keyword A key of a schema node, not a property name.
/// @return True when the keyword is compared or deliberately ignored.
[[nodiscard]] MORPH_API bool isClassifiedSchemaKeyword(std::string_view keyword) noexcept;

}  // namespace morph::forms
