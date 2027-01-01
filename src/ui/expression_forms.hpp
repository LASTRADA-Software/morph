// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <morph/ui/expression.hpp>
#include <string_view>

/// @file
/// @brief The forms of `expr/1` by their keys, which the parser and `documentSize` read.

namespace morph::ui::detail {

/// @brief The keys a form of an expression may carry beside its own.
struct FormKeys {
    /// @brief The form's own key.
    std::string_view key;
    /// @brief The form.
    ExprKind kind;
    /// @brief The keys allowed beside it.
    std::array<std::string_view, 3> companions;
};

// NOLINTBEGIN(modernize-use-designated-initializers,readability-trailing-comma): one row per form reads as a table. A trailing comma would put every row member on a line of its own.
/// @brief Every form.
inline constexpr std::array<FormKeys, 24> kForms = {{
    {"lit", ExprKind::Literal, {"as", ""}},
    {"ref", ExprKind::Ref, {}},
    {"row", ExprKind::Row, {}},
    {"query", ExprKind::Query, {}},
    {"pending", ExprKind::Pending, {}},
    {"error", ExprKind::Error, {}},
    {"result", ExprKind::Result, {}},
    {"errorKind", ExprKind::ErrorKind, {}},
    {"refusal", ExprKind::Refusal, {}},
    {"can", ExprKind::Can, {}},
    {"pref", ExprKind::Pref, {}},
    {"fn", ExprKind::Call, {"args", ""}},
    {"t", ExprKind::Call, {"fallback", "args"}},
    {"if", ExprKind::If, {}},
    {"obj", ExprKind::Object, {}},
    {"list", ExprKind::List, {}},
    {"map", ExprKind::Map, {"as", "to"}},
    {"filter", ExprKind::Filter, {"as", "where"}},
    {"sort", ExprKind::Sort, {"as", "by", "order"}},
    {"runs", ExprKind::Runs, {"as", "by"}},
    {"env", ExprKind::Env, {}},
    {"session", ExprKind::Session, {}},
    {"host", ExprKind::Host, {}},
    {"get", ExprKind::Get, {"path", ""}},
}};
// NOLINTEND(modernize-use-designated-initializers,readability-trailing-comma)

}  // namespace morph::ui::detail
