// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file forms/definition_values.hpp
/// @brief The values of fields a definition declares at run time, carried by one compiled action, and the interface
///        a host supplies the definitions through.
///
/// An action holds a `DefinitionValues` member: the definition's id and version, and a map from field name to the
/// value's JSON text. The fields are named by data, not by the action's C++ members, so one compiled action carries
/// every definition. `forms/definition_check.hpp` checks the values against the named definition version before the
/// handler runs. Specified in `docs/spec/forms/definition_values.md`.

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <glaze/glaze.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "../detail/reflected_member.hpp"

namespace morph::forms {

/// @brief The most fields one `DefinitionValues` carries, and the most a runtime schema a form builds from declares.
inline constexpr std::size_t kMaxDefinitionFields = 256;
/// @brief The longest field name, in bytes.
inline constexpr std::size_t kMaxDefinitionFieldNameBytes = 128;
/// @brief The longest definition id, in bytes.
inline constexpr std::size_t kMaxDefinitionIdBytes = 128;
/// @brief The longest JSON text of one field's value, in bytes.
inline constexpr std::size_t kMaxDefinitionValueBytes = 4096;
/// @brief How deep one field's value nests objects and arrays: a scalar is 0, a Decimal `{num, den, dp}` or a list of
///        scalars is 1.
inline constexpr std::size_t kMaxDefinitionValueDepth = 1;
/// @brief The longest schema text a definition is read from, in bytes.
inline constexpr std::size_t kMaxDefinitionSchemaBytes = std::size_t{256} * 1024;

/// @brief A runtime field's value as the JSON text the body carried, byte for byte, by field name.
using DefinitionFieldValues = std::map<std::string, glz::raw_json, std::less<>>;

/// @brief The values of the fields one definition version declares, as one member of a compiled action.
///
/// On the wire it is `{"definition": "<id>", "version": <n>, "fields": {"<name>": <value>, ...}}`. A value is kept as
/// the text it arrived as, so an exact value keeps every digit through decode, the journal and replay.
///
/// Decoding replaces the whole value: a body read into a populated `DefinitionValues` leaves none of the fields it
/// held before, and a key the body leaves out takes its default.
struct DefinitionValues {
    /// @brief The definition's id, unique within the `IDefinitionSource` of the model the action is addressed to.
    std::string definition;
    /// @brief The definition version the values were filled in under; they are checked against this version only.
    std::uint32_t version = 0;
    /// @brief The values, by field name.
    DefinitionFieldValues fields;
};

/// @brief Where a model's definitions come from: the schema text of a definition version, supplied by the host.
///
/// `schema` may throw. A throw refuses the action that asked: the check does not run, the handler does not run,
/// and the exception propagates unchanged, as any guard's throw does.
class IDefinitionSource {
public:
    /// @brief Destroys the source.
    virtual ~IDefinitionSource() = default;
    /// @brief Default-constructs the source.
    IDefinitionSource() = default;
    /// @brief Not copyable: a source is held by reference.
    IDefinitionSource(IDefinitionSource const&) = delete;
    /// @brief Not copyable: a source is held by reference.
    /// @return Never.
    IDefinitionSource& operator=(IDefinitionSource const&) = delete;
    /// @brief Not movable: a source is held by reference.
    IDefinitionSource(IDefinitionSource&&) = delete;
    /// @brief Not movable: a source is held by reference.
    /// @return Never.
    IDefinitionSource& operator=(IDefinitionSource&&) = delete;

    /// @brief The schema of definition @p id at @p version, in the vocabulary `FormModel::fromSchema` reads.
    /// @param definitionId The definition's id.
    /// @param version      The version.
    /// @return The schema text, or `std::nullopt` when the source has no such definition or no such version of it.
    [[nodiscard]] virtual std::optional<std::string> schema(std::string_view definitionId,
                                                            std::uint32_t version) const = 0;
};

/// @brief The definition version a `DefinitionValues` names, or the one an action's target is bound to.
struct DefinitionKey {
    /// @brief The definition's id.
    std::string definition;
    /// @brief The version.
    std::uint32_t version = 0;
    /// @brief Member-wise equality.
    /// @param other The other key.
    /// @return `true` when id and version match.
    bool operator==(DefinitionKey const& other) const = default;
};

/// @brief A model whose actions' `DefinitionValues` are checked against its own definitions: `model.definitions()`
///        returns the `IDefinitionSource` they are looked up in.
template <typename Model>
concept ProvidesDefinitions = requires(Model const& model) {
    { model.definitions() } -> std::convertible_to<IDefinitionSource const&>;
};

/// @brief A model that says which definition version an action's target is bound to:
///        `model.expectedDefinition(action)` returns it, or `std::nullopt` when the target is bound to none. Values
///        naming any other version are refused, so a client cannot choose the rules its values are checked under.
template <typename Model, typename Action>
concept BindsDefinitions = requires(Model const& model, Action const& action) {
    { model.expectedDefinition(action) } -> std::convertible_to<std::optional<DefinitionKey>>;
};

// The guard an action declares (`using guard = morph::forms::DefinitionValuesGuard;`) to have its `DefinitionValues`
// members checked against the addressed model's definitions. Defined in `forms/definition_check.hpp`, which every
// execution site of such an action includes.
struct DefinitionValuesGuard;

namespace detail {

/// @brief The members `DefinitionValues` reads and writes, decoded into a fresh object so a read replaces the whole
///        value.
struct DefinitionValuesWire {
    /// @brief `DefinitionValues::definition`.
    std::string definition;
    /// @brief `DefinitionValues::version`.
    std::uint32_t version = 0;
    /// @brief `DefinitionValues::fields`.
    DefinitionFieldValues fields;
};

/// @brief Whether @p T is a `std::optional`.
/// @tparam T The type.
template <typename T>
struct IsOptional : std::false_type {};

/// @brief A `std::optional` is one.
/// @tparam T The optional's value type.
template <typename T>
struct IsOptional<std::optional<T>> : std::true_type {};

/// @brief How many members @p T reflects, counted without reading their names: an action declared in an anonymous
///        namespace has no name glaze can read under clang, and the walk below needs only the members.
/// @tparam T A reflected aggregate or a glz::meta object.
/// @return The member count.
template <typename T>
[[nodiscard]] consteval std::size_t reflectedMemberCount() {
    if constexpr (glz::glaze_object_t<T>) {
        return glz::reflect<T>::size;
    } else {
        return glz::detail::count_members<T>;
    }
}

/// @brief Whether @p T is a `std::variant`, `std::pair` or `std::tuple`, whose element types `HoldsAny` walks.
template <typename T>
struct ElementTypes : std::false_type {};
template <typename... Elements>
struct ElementTypes<std::variant<Elements...>> : std::true_type {
    using List = std::tuple<Elements...>;
};
template <typename First, typename Second>
struct ElementTypes<std::pair<First, Second>> : std::true_type {
    using List = std::tuple<First, Second>;
};
template <typename... Elements>
struct ElementTypes<std::tuple<Elements...>> : std::true_type {
    using List = std::tuple<Elements...>;
};

/// @brief What a smart pointer points at.
template <typename T>
struct PointedAt : std::false_type {};
template <typename Target, typename Deleter>
struct PointedAt<std::unique_ptr<Target, Deleter>> : std::true_type {
    using Type = Target;
};
template <typename Target>
struct PointedAt<std::shared_ptr<Target>> : std::true_type {
    using Type = Target;
};

/// @brief Whether a value of @p T holds a `DefinitionValues` at any depth: itself, in an optional, a smart pointer, a
///        variant, a pair, a tuple, a range, a map's values or a reflected member.
/// @tparam T     The type.
/// @tparam Depth How deep the walk is; it stops past 8, which bounds it through recursive types.
/// @return `true` when one is found.
// NOLINTBEGIN(bugprone-branch-clone): a leaf and a shape with no members both hold none.
template <typename T, int Depth = 0>
[[nodiscard]] consteval bool holdsDefinitionValues() {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<U, DefinitionValues>) {
        return true;
    } else if constexpr (Depth > 8 || std::is_arithmetic_v<U> || std::is_enum_v<U> || glz::str_t<U> ||
                         std::is_same_v<U, glz::raw_json>) {
        return false;
    } else if constexpr (IsOptional<U>::value) {
        return holdsDefinitionValues<typename U::value_type, Depth + 1>();
    } else if constexpr (PointedAt<U>::value) {
        return holdsDefinitionValues<typename PointedAt<U>::Type, Depth + 1>();
    } else if constexpr (ElementTypes<U>::value) {
        return []<std::size_t... I>(std::index_sequence<I...>) {
            return (holdsDefinitionValues<std::tuple_element_t<I, typename ElementTypes<U>::List>, Depth + 1>() ||
                    ...);
        }(std::make_index_sequence<std::tuple_size_v<typename ElementTypes<U>::List>>{});
    } else if constexpr (glz::readable_map_t<U>) {
        return holdsDefinitionValues<typename U::mapped_type, Depth + 1>();
    } else if constexpr (glz::range<U>) {
        return holdsDefinitionValues<glz::range_value_t<U>, Depth + 1>();
    } else if constexpr (glz::reflectable<U> || glz::glaze_object_t<U>) {
        return []<std::size_t... I>(std::index_sequence<I...>) {
            return (holdsDefinitionValues<decltype(::morph::detail::reflectedMember<I>(std::declval<U&>())),
                                          Depth + 1>() ||
                    ...);
        }(std::make_index_sequence<reflectedMemberCount<U>()>{});
    } else {
        return false;
    }
}
// NOLINTEND(bugprone-branch-clone)

/// @brief How many top-level members of @p Action are a `DefinitionValues`.
/// @tparam Action The action.
/// @return The count; 0 for a type that is neither reflected nor a `glz::meta` object.
template <typename Action>
[[nodiscard]] consteval std::size_t topLevelDefinitionValues() {
    if constexpr (glz::reflectable<Action> || glz::glaze_object_t<Action>) {
        return []<std::size_t... I>(std::index_sequence<I...>) {
            return (std::size_t{0} + ... +
                    (std::is_same_v<
                         std::remove_cvref_t<decltype(::morph::detail::reflectedMember<I>(std::declval<Action&>()))>,
                         DefinitionValues>
                         ? std::size_t{1}
                         : std::size_t{0}));
        }(std::make_index_sequence<reflectedMemberCount<Action>()>{});
    } else {
        return 0;
    }
}

/// @brief Whether a member of @p Action holds a `DefinitionValues` other than as the member itself: inside an
///        optional, a range, a map or a nested struct, where no check reaches it.
/// @tparam Action The action.
/// @return `true` when one member does.
template <typename Action>
[[nodiscard]] consteval bool nestsDefinitionValues() {
    if constexpr (glz::reflectable<Action> || glz::glaze_object_t<Action>) {
        return []<std::size_t... I>(std::index_sequence<I...>) {
            return (
                (!std::is_same_v<
                     std::remove_cvref_t<decltype(::morph::detail::reflectedMember<I>(std::declval<Action&>()))>,
                     DefinitionValues> &&
                 holdsDefinitionValues<decltype(::morph::detail::reflectedMember<I>(std::declval<Action&>())), 1>()) ||
                ...);
        }(std::make_index_sequence<reflectedMemberCount<Action>()>{});
    } else {
        return false;
    }
}

}  // namespace detail

}  // namespace morph::forms

namespace glz {

/// @brief Reads a `DefinitionValues` into a fresh object and moves it in: a map read keeps the entries it already
///        held, so a read into a populated value would otherwise keep fields the body does not carry.
template <>
struct from<JSON, morph::forms::DefinitionValues> {
    /// @brief Reads the value.
    /// @tparam Opts The read options.
    /// @param value The destination.
    /// @param ctx   The read context.
    /// @param iter  The read position.
    /// @param end   The end of the input.
    template <auto Opts>
    static void op(auto&& value, is_context auto&& ctx, auto&& iter, auto end) {
        morph::forms::detail::DefinitionValuesWire fresh;
        parse<JSON>::op<Opts>(fresh, ctx, iter, end);
        if (bool(ctx.error)) [[unlikely]] {
            return;
        }
        value.definition = std::move(fresh.definition);
        value.version = fresh.version;
        value.fields = std::move(fresh.fields);
    }
};

/// @brief Writes a `DefinitionValues` as its three members.
template <>
struct to<JSON, morph::forms::DefinitionValues> {
    /// @brief Writes the value.
    /// @tparam Opts The write options.
    /// @param value The value.
    /// @param ctx   The write context.
    /// @param args  The output buffer and position.
    template <auto Opts>
    static void op(auto&& value, is_context auto&& ctx, auto&&... args) {
        morph::forms::detail::DefinitionValuesWire const wire{
            .definition = value.definition, .version = value.version, .fields = value.fields};
        serialize<JSON>::op<Opts>(wire, ctx, args...);
    }
};

}  // namespace glz
