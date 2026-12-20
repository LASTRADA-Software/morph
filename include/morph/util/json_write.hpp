// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <expected>
#include <glaze/glaze.hpp>
#include <string>

/// @file
/// @brief The JSON writer every glaze write of a value that can hold text goes through.

namespace morph::json {

/// @brief glaze's write options with ASCII control bytes escaped.
///
/// glaze's default options leave U+0000 through U+001F raw inside a string. That is not JSON (RFC 8259 requires them
/// escaped), and glaze's own reader refuses it, so a value holding, say, a vertical tab pasted from a word processor
/// writes text that does not read back. Worse, once the same string also holds an escaped character, glaze's chunked
/// fast path rewrites such a byte as two NULs while writing, so the damage cannot be repaired afterwards. Escaping is
/// lossless: glaze's reader turns `\\uXXXX` back into the byte, so the value round-trips.
struct EscapingWriteOpts : glz::opts {
    /// @brief Emit control bytes as `\\uXXXX` rather than raw.
    // NOLINTNEXTLINE(readability-identifier-naming) — the name is glaze's, not ours; the option is matched by name.
    bool escape_control_characters = true;
};

/// @brief @p value as JSON text, with every control byte inside a string escaped.
///
/// The one way `include/morph` and `src` write JSON with glaze; `scripts/check_json_writers.py` refuses a new direct
/// `glz::write_json` call. Reading needs no counterpart: glaze's reader already accepts the escapes.
/// @tparam T The value's type: anything glaze can write.
/// @param value The value.
/// @return The text, or glaze's error when the value cannot be written.
template <typename T>
[[nodiscard]] std::expected<std::string, glz::error_ctx> write(T const& value) {
    // Written into a local that is then moved out. glaze's own string-returning overload braces its buffer into the
    // result, which copies it: one more allocation for every write.
    std::string text;
    if (glz::error_ctx const error = glz::write<EscapingWriteOpts{}>(value, text)) {
        return std::unexpected(error);
    }
    return text;
}

}  // namespace morph::json
