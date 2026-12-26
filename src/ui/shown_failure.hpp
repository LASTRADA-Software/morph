// SPDX-License-Identifier: Apache-2.0

// The wording of a failure on a surface a person reads: a screen's `error`, a form's `onError` value, a table's
// status line.

#pragma once

#include <exception>
#include <morph/export.hpp>
#include <morph/ui/expression.hpp>
#include <string>
#include <string_view>

namespace morph::ui::detail {

/// @brief What a person reads for a failure that is internal: never its text, which is logged here at warning level.
/// @param detail What went wrong, for the log.
/// @param format The session's formatting, whose catalogue and locale word the sentence.
/// @return The catalogue's message for `morph.failure.generic`, or `This could not be completed.`.
[[nodiscard]] MORPH_API std::string shownInternalFailure(std::string_view detail, FormatContext const& format);

/// @brief What a person reads for @p error: a refusal's own text, or `shownInternalFailure`'s sentence for anything
///        else, whose own text is logged.
/// @param error The failure.
/// @param format The session's formatting.
/// @return The refusal's `what()`, or the sentence.
[[nodiscard]] std::string shownFailureText(std::exception_ptr const& error, FormatContext const& format);

}  // namespace morph::ui::detail
