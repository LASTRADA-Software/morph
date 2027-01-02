// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file util/secret.hpp
/// @brief `Secret<T>`, a value a handler reads and a journal never stores: a password, an access token.
///
/// An action or a result declares the member as `morph::Secret<std::string>`. Callers, handlers, validators and the
/// wire work with the real value, and the member's JSON and schema are those of the plain type. A journal entry holds
/// `kRedactedSecret` in its place (`core/redaction.hpp`).
///
/// The value is read by calling `reveal()` and no other way: `Secret` does not convert to its value, has no formatter
/// and no stream operator, so a log line that names one does not compile. Specified in `docs/spec/util/secret.md`.

#include <concepts>
#include <glaze/glaze.hpp>
#include <morph/core/payload_shape_tag.hpp>
#include <string_view>
#include <type_traits>
#include <utility>

#include "../attributes.hpp"

namespace morph {

/// @brief What a redacting write puts in place of every `Secret`, whether the secret holds something or not.
inline constexpr std::string_view kRedactedSecret = "[secret]";

/// @brief A value the journal never stores and nothing prints.
/// @tparam T The value's type. For a value that may be missing, write `std::optional<Secret<T>>`.
template <typename T>
class Secret {
    static_assert(!glz::null_t<T>,
                  "a Secret of an optional would be written as null where the plain member is left out; write "
                  "std::optional<Secret<T>>");

public:
    /// @brief Holds a default-constructed value.
    constexpr Secret() = default;

    /// @brief Holds @p value. Implicit, so an action is filled as it is with a plain member: `{.password = text}`.
    /// @tparam U The type given; any that converts to `T`.
    /// @param value The value.
    template <typename U>
        requires(!std::same_as<std::remove_cvref_t<U>, Secret> && std::convertible_to<U, T>)
    // NOLINTNEXTLINE(google-explicit-constructor, hicpp-explicit-conversions, bugprone-forwarding-reference-overload)
    constexpr Secret(U&& value) : _value(std::forward<U>(value)) {}

    /// @brief The value itself. Whoever calls this is responsible for where it goes.
    /// @return A reference into this `Secret`, valid only for as long as it is.
    [[nodiscard]] constexpr T const& reveal() const noexcept MORPH_LIFETIMEBOUND { return _value; }

    /// @brief Whether both hold equal values. Not a constant-time comparison: it does not check a password.
    /// @param other The other secret.
    /// @return `true` when the values are equal.
    [[nodiscard]] constexpr bool operator==(Secret const& other) const
        requires std::equality_comparable<T>
    = default;

private:
    T _value{};
};

namespace detail {

/// @brief Whether @p T is a `Secret`.
/// @tparam T The type.
template <typename T>
inline constexpr bool kIsSecret = false;

/// @brief `true` for a `Secret`.
template <typename T>
inline constexpr bool kIsSecret<Secret<T>> = true;

/// @brief The type a member's value has: `T` for a `Secret<T>`, else the type itself.
/// @tparam T The member's type.
template <typename T>
struct Revealed {
    /// @brief The type itself.
    using Type = T;
};

/// @brief The value's type of a `Secret`.
template <typename T>
struct Revealed<Secret<T>> {
    /// @brief The value's type.
    using Type = T;
};

/// @brief Whether write options ask for `kRedactedSecret` in place of every `Secret`.
///
/// The option is found by its name, as glaze finds its own, so options that do not declare it write the value.
/// @tparam Opts The glaze write options.
/// @return Whether they do.
template <auto Opts>
[[nodiscard]] consteval bool redactsSecrets() {
    if constexpr (requires { Opts.redact_secrets; }) {
        return Opts.redact_secrets;
    } else {
        return false;
    }
}

}  // namespace detail

}  // namespace morph

/// @brief The schema name of a `Secret<T>` is `T`'s, so a schema does not change when a member becomes secret.
template <typename T>
struct glz::meta<morph::Secret<T>> {
    /// @brief `T`'s own name.
    static constexpr std::string_view name = glz::name_v<T>;
};

namespace glz {

/// @brief Reads a `Secret<T>` exactly as a `T`, into a fresh value that replaces the one it held.
/// @tparam T The value's type.
template <typename T>
struct from<JSON, morph::Secret<T>> {
    /// @brief Reads the value.
    /// @tparam Opts The read options.
    /// @param value The destination.
    /// @param ctx   The read context.
    /// @param iter  The read position.
    /// @param end   The end of the input.
    template <auto Opts>
    static void op(auto&& value, is_context auto&& ctx, auto&& iter, auto end) {
        T fresh{};
        parse<JSON>::op<Opts>(fresh, ctx, iter, end);
        if (bool(ctx.error)) [[unlikely]] {
            return;
        }
        value = morph::Secret<T>{std::move(fresh)};
    }
};

/// @brief Writes a `Secret<T>` as its `T`, or as `morph::kRedactedSecret` under options that redact secrets.
/// @tparam T The value's type.
template <typename T>
struct to<JSON, morph::Secret<T>> {
    /// @brief Writes the value or the placeholder.
    /// @tparam Opts The write options.
    /// @param value The secret.
    /// @param ctx   The write context.
    /// @param args  The output buffer and position.
    template <auto Opts>
    static void op(auto&& value, is_context auto&& ctx, auto&&... args) {
        if constexpr (morph::detail::redactsSecrets<Opts>()) {
            serialize<JSON>::op<Opts>(morph::kRedactedSecret, ctx, args...);
        } else {
            serialize<JSON>::op<Opts>(value.reveal(), ctx, args...);
        }
    }
};

}  // namespace glz

namespace glz::detail {

/// @brief The schema of a `Secret<T>` is `T`'s own.
/// @tparam T The value's type.
template <typename T>
struct to_json_schema<morph::Secret<T>> {
    /// @brief Emits the schema.
    /// @tparam Opts Glaze options.
    /// @param outSchema Schema being built.
    /// @param defs      Schema definitions.
    template <auto Opts>
    static void op(auto& outSchema, auto& defs) {
        to_json_schema<T>::template op<Opts>(outSchema, defs);
    }
};

}  // namespace glz::detail

/// @brief The stable shape name of a `Secret<T>`, with `T`'s shape inside. An entry recorded while the member was
///        plain holds the value, and one recorded since holds the placeholder, so the two have different shapes.
/// @tparam T The value's type.
template <typename T>
struct morph::model::PayloadShapeTag<morph::Secret<T>> {
    /// @brief The value's type, rendered inside this name.
    using Inner = T;

    /// @brief The shape name.
    /// @return `"secret"`.
    static constexpr std::string_view name() { return "secret"; }
};
