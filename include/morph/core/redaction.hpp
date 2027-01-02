// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file core/redaction.hpp
/// @brief Which types hold a `Secret`, and the JSON that leaves every one of them out.

#include <cstddef>
#include <glaze/glaze.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "../detail/reflected_member.hpp"
#include "../forms/definition_values.hpp"
#include "../util/json_write.hpp"
#include "../util/secret.hpp"

namespace morph {

namespace detail {

/// @brief One object per type; its address tells types apart during constant evaluation.
/// @tparam T The type.
template <typename T>
inline constexpr char kTypeMark = 0;

/// @brief Walks the types a value of @p T holds, looking for a `Secret`. Each type is entered once, so a recursive
///        type ends and no depth is out of reach.
/// @tparam T The type.
/// @param seen The types entered so far.
/// @return `true` when a `Secret` is found in @p T, outside the types already entered.
// NOLINTBEGIN(bugprone-branch-clone, misc-no-recursion): a leaf and an entered type both hold none; types nest.
template <typename T>
[[nodiscard]] consteval bool findsSecret(std::vector<char const*>& seen) {
    using U = std::remove_cvref_t<T>;
    if constexpr (kIsSecret<U>) {
        return true;
    } else if constexpr (std::is_arithmetic_v<U> || std::is_enum_v<U> || glz::str_t<U> ||
                         std::is_same_v<U, glz::raw_json>) {
        return false;
    } else {
        for (char const* const mark : seen) {
            if (mark == &kTypeMark<U>) {
                return false;
            }
        }
        seen.push_back(&kTypeMark<U>);
        if constexpr (::morph::forms::detail::IsOptional<U>::value) {
            return findsSecret<typename U::value_type>(seen);
        } else if constexpr (::morph::forms::detail::PointedAt<U>::value) {
            return findsSecret<typename ::morph::forms::detail::PointedAt<U>::Type>(seen);
        } else if constexpr (::morph::forms::detail::ElementTypes<U>::value) {
            using List = ::morph::forms::detail::ElementTypes<U>::List;
            return [&]<std::size_t... I>(std::index_sequence<I...>) consteval {
                return (findsSecret<std::tuple_element_t<I, List>>(seen) || ...);
            }(std::make_index_sequence<std::tuple_size_v<List>>{});
        } else if constexpr (glz::readable_map_t<U>) {
            return findsSecret<typename U::mapped_type>(seen);
        } else if constexpr (glz::range<U>) {
            return findsSecret<glz::range_value_t<U>>(seen);
        } else if constexpr (glz::reflectable<U> || glz::glaze_object_t<U>) {
            return [&]<std::size_t... I>(std::index_sequence<I...>) consteval {
                return (findsSecret<decltype(reflectedMember<I>(std::declval<U&>()))>(seen) || ...);
            }(std::make_index_sequence<::morph::forms::detail::reflectedMemberCount<U>()>{});
        } else {
            return false;
        }
    }
}
// NOLINTEND(bugprone-branch-clone, misc-no-recursion)

/// @brief `holdsSecret<T>()`, worked out once per type.
/// @tparam T The type.
template <typename T>
inline constexpr bool kHoldsSecret = []() consteval {
    std::vector<char const*> seen;
    return findsSecret<T>(seen);
}();

/// @brief The write options of `redactedJson`.
struct RedactingEscapingWriteOpts : ::morph::json::EscapingWriteOpts {
    /// @brief Write `kRedactedSecret` in place of every `Secret`.
    // NOLINTNEXTLINE(readability-identifier-naming): found by name, in the style of glaze's own options.
    bool redact_secrets = true;
};

}  // namespace detail

/// @brief Whether a value of @p T can hold a `Secret` at any depth: itself, in an optional, a smart pointer, a
///        variant, a pair, a tuple, a list, a map's values or a reflected member.
///
/// A type that reads and writes itself with its own glaze codec shows none of its members, so a `Secret` inside one
/// is not found.
/// @tparam T The type.
/// @return `true` when it can.
template <typename T>
[[nodiscard]] consteval bool holdsSecret() {
    return detail::kHoldsSecret<std::remove_cvref_t<T>>;
}

/// @brief @p value as JSON with `kRedactedSecret` in place of every `Secret` in it: what a journal entry holds. An
///        application that writes its own entries, such as an outbox row, encodes them with this.
/// @tparam T The value's type.
/// @param value The value.
/// @return The JSON.
/// @throws std::runtime_error when glaze cannot write the value.
template <typename T>
[[nodiscard]] std::string redactedJson(T const& value) {
    std::string text;
    if (auto const error = glz::write<detail::RedactingEscapingWriteOpts{}>(value, text)) {
        throw std::runtime_error{"a value with its secrets left out does not write: " +
                                 glz::format_error(glz::error_ctx{.count = error.count, .ec = error.ec})};
    }
    return text;
}

}  // namespace morph
