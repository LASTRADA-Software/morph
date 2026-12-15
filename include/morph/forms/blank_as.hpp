// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file forms/blank_as.hpp
/// @brief `morph::forms::BlankAs`, what a blank string field submits, and `morph::forms::Blankable<T>`, the member
///        type that carries the state a cleared field is sent as.
///
/// Its own header because both the schema emitters (`forms.hpp`) and the forms engine's field model
/// (`forms/engine/field_model.hpp`) name `BlankAs`, and the field model must not include the emitters.
///
/// An edit form whose model reads a missing member as "leave unchanged" needs a third state for a field the user
/// emptied. `Blankable<T>` carries it: on the wire an absent member is left out, a cleared one is `null`, and a value
/// is the value. The schema emitter marks a `Blankable` member `"x-blankAs": "empty"`, which is what makes the forms
/// engine send `null` for a field the user cleared. See docs/spec/forms/forms.md, "Clearing a field in an edit form".

#include <concepts>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "../attributes.hpp"
#include "../core/payload_shape_tag.hpp"

namespace morph::forms {

/// @brief What a renderer submits for a string field the user left blank
///        (`FieldMeta::blankAs`).
enum class BlankAs : std::uint8_t {
    /// Blank is "no value": the member is left out of the payload (the default).
    Omit,
    /// Blank, once the field was prefilled or edited, is sent as cleared (`null`); emitted as
    /// `"x-blankAs": "empty"`. Only a `Blankable` member can hold it.
    Empty,
};

}  // namespace morph::forms
namespace morph::forms {

/// @brief The state of a `Blankable` member that was never set: left out of the body.
struct Absent {
    /// @brief Every `Absent` is equal to every other.
    /// @return `true`.
    [[nodiscard]] constexpr bool operator==(Absent const&) const noexcept = default;
};

/// @brief The state of a `Blankable` member the user emptied: `null` in the body.
struct Cleared {
    /// @brief Every `Cleared` is equal to every other.
    /// @return `true`.
    [[nodiscard]] constexpr bool operator==(Cleared const&) const noexcept = default;
};

/// @brief A form member with three states: absent (never set), cleared (the user emptied it) and a value.
///
/// Only a value is engaged: a cleared member counts as empty for every rule kind, exactly as an absent one does.
/// What sets cleared apart is the wire, where it is sent as `null` while an absent member is left out, so a handler
/// can tell "clear the stored value" from "leave it as it is".
///
/// @tparam T The value type. The forms engine produces the cleared state for a text field only, so the schema
///           emitter accepts `Blankable<std::string>` alone.
template <typename T>
struct Blankable {
    static_assert(!std::same_as<T, Absent> && !std::same_as<T, Cleared>, "Blankable<T>: T is the value type");

    /// @brief The state: `Absent`, `Cleared`, or the value.
    std::variant<Absent, Cleared, T> state{};

    /// @brief Constructs the absent state.
    constexpr Blankable() noexcept = default;

    /// @brief Constructs the absent state, spelled out.
    constexpr Blankable(Absent /*unused*/) noexcept {}

    /// @brief Constructs the cleared state.
    constexpr Blankable(Cleared /*unused*/) noexcept : state{Cleared{}} {}

    /// @brief Constructs a value.
    /// @tparam U Anything `T` is constructible from.
    /// @param value The value.
    template <typename U>
        requires std::constructible_from<T, U&&> && (!std::same_as<std::remove_cvref_t<U>, Blankable>) &&
                 (!std::same_as<std::remove_cvref_t<U>, Absent>) && (!std::same_as<std::remove_cvref_t<U>, Cleared>)
    // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions) -- a value converts, as into std::optional
    constexpr Blankable(U&& value) : state{std::in_place_index<2>, std::forward<U>(value)} {}

    /// @brief Whether the member is present on the wire: cleared or a value.
    ///
    /// This is the test glaze uses to leave a member out of an object it writes, so only the absent state is
    /// skipped. It is not engagement; use `hasValue()` for that.
    /// @return `false` for the absent state only.
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return state.index() != 0; }

    /// @brief Whether the member holds a value, which is what the forms rules call engaged.
    /// @return `true` for a value, `false` when absent or cleared.
    [[nodiscard]] constexpr bool hasValue() const noexcept { return state.index() == 2; }

    /// @brief Whether the user cleared the member.
    /// @return `true` for the cleared state only.
    [[nodiscard]] constexpr bool cleared() const noexcept { return state.index() == 1; }

    /// @brief Whether the member was never set.
    /// @return `true` for the absent state only.
    [[nodiscard]] constexpr bool absent() const noexcept { return state.index() == 0; }

    /// @brief Unchecked access to the value. Undefined unless `hasValue()`, as `std::optional::operator*` is.
    /// @return The value, a reference into this member.
    [[nodiscard]] constexpr T const& operator*() const noexcept MORPH_LIFETIMEBOUND { return *std::get_if<2>(&state); }

    /// @brief The value, or @p fallback when the member is absent or cleared.
    /// @param fallback What to return without a value.
    /// @return A copy of the value, or @p fallback.
    [[nodiscard]] constexpr T valueOr(T fallback) const {
        return hasValue() ? *std::get_if<2>(&state) : std::move(fallback);
    }

    /// @brief Equality of state and, for two values, of value.
    /// @param other The member to compare with.
    /// @return `true` when both hold the same state and, if values, equal ones.
    [[nodiscard]] constexpr bool operator==(Blankable const& other) const = default;
};

namespace detail {

/// @brief Trait: is `T` some `Blankable<...>`?
template <typename T>
struct IsBlankable : std::false_type {};

template <typename T>
struct IsBlankable<Blankable<T>> : std::true_type {};

}  // namespace detail

/// @brief `true` when `T` (cvref-stripped) is a `morph::forms::Blankable`.
template <typename T>
inline constexpr bool isBlankable = detail::IsBlankable<std::remove_cvref_t<T>>::value;

}  // namespace morph::forms

/// @brief A `Blankable<T>` in a payload's shape is `x{blankable:<T's shape>}`: the two empty states have no members
///        of their own to describe, and the codec is custom, so glaze's structure would say nothing true about it.
/// @tparam T The value type.
template <typename T>
struct morph::model::PayloadShapeTag<morph::forms::Blankable<T>> {
    /// @brief The value type, rendered inside this tag.
    using Inner = T;

    /// @brief The shape name.
    /// @return `"blankable"`.
    static std::string_view name() { return "blankable"; }
};

/// @brief Writes a `Blankable`: a value as the value, a cleared member as `null`.
///
/// Inside an object glaze has already left an absent member out (`explicit operator bool` is false), so this writes
/// an absent member only where nothing can be left out: at the top level, as an array element, or with
/// `skip_null_members` off. There it is `null`, which reads back as cleared.
/// @tparam T The value type.
template <typename T>
struct glz::to<glz::JSON, morph::forms::Blankable<T>> {
    /// @brief Serialises @p value.
    /// @tparam Opts The glaze options in force.
    /// @param value The member to write.
    /// @param ctx   The glaze context.
    /// @param args  The output buffer and its cursor.
    template <auto Opts>
    static void op(auto&& value, is_context auto&& ctx, auto&&... args) {
        if (value.hasValue()) {
            serialize<JSON>::op<Opts>(*value, ctx, args...);
        } else {
            serialize<JSON>::op<Opts>(nullptr, ctx, args...);
        }
    }
};

/// @brief Reads a `Blankable`: `null` as cleared, anything else as a value.
///
/// A member missing from the input is never read, so it keeps the state it had: decoding into an already-populated
/// object leaves it as it was, as glaze leaves a `std::optional`. On a value that fails to parse, the state is left
/// as it was and the error is reported.
/// @tparam T The value type.
template <typename T>
struct glz::from<glz::JSON, morph::forms::Blankable<T>> {
    /// @brief Parses into @p value.
    /// @tparam Opts The glaze options in force.
    /// @param value The member to fill.
    /// @param ctx   The glaze context.
    /// @param iter  The read cursor.
    /// @param end   The end of the input.
    template <auto Opts>
    static void op(auto&& value, is_context auto&& ctx, auto&& iter, auto end) {
        constexpr auto unhandled = ws_handled_off<Opts>();
        if constexpr (!check_ws_handled(Opts)) {
            if (skip_ws<unhandled>(ctx, iter, end)) {
                return;
            }
        }
        if (*iter == 'n') {
            ++iter;
            if constexpr (!unhandled.null_terminated) {
                if (iter == end) [[unlikely]] {
                    ctx.error = error_code::unexpected_end;
                    return;
                }
            }
            match<"ull", unhandled>(ctx, iter, end);
            if (bool(ctx.error)) [[unlikely]] {
                return;
            }
            value.state = morph::forms::Cleared{};
            return;
        }
        T parsed{};
        parse<JSON>::op<ws_handled<unhandled>()>(parsed, ctx, iter, end);
        if (bool(ctx.error)) [[unlikely]] {
            return;
        }
        value.state.template emplace<2>(std::move(parsed));
    }
};
