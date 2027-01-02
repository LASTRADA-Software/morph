// SPDX-License-Identifier: Apache-2.0
//
// `documentSize`: what a document measures against the loader's bounds, also when the loader refuses it.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <morph/ui/document.hpp>
#include <morph/ui/document_size.hpp>
#include <morph/ui/expression.hpp>
#include <morph/ui/value.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "ui_corpus.hpp"

namespace ui = morph::ui;

namespace {

/// How many nodes the loader made for @p expr. It does not count the plain key and fallback of a `{"t": ...}`, nor the
/// record it makes of its arguments, since they are no operands of their own; `{"fn": "t"}` has only operands.
// NOLINTNEXTLINE(misc-no-recursion): an expression is a tree of at most 256 nodes.
std::size_t nodesOf(ui::Expr const& expr) {
    std::size_t count = 1;
    for (std::size_t index = 0; index < expr.args.size(); ++index) {
        ui::Expr const& operand = *expr.args[index];
        bool const plain =
            expr.kind == ui::ExprKind::Call && expr.function == ui::FunctionId::Translate &&
            (operand.path.ends_with("/t") || operand.path.ends_with("/fallback") || operand.path.ends_with("/args"));
        count += nodesOf(operand) - (plain ? 1U : 0U);
    }
    for (auto const& [name, field] : expr.fields) {
        count += nodesOf(*field);
    }
    return count;
}

/// The list @p name of a corpus file.
ui::Json::array_t listOf(char const* corpus, std::string_view name) {
    return ui::testing::member(ui::testing::loadCorpus(corpus), name).get_array();
}

/// @p json as text.
std::string written(ui::Json const& json) { return morph::json::write(json).value_or(std::string{}); }

}  // namespace

// Mutations: count each object and not each operand (a plain constant is left out); descend into `lit`; take the keys
// of an `obj` for forms.
TEST_CASE("ui document size: an expression counts the nodes the loader counts", "[ui][document][size]") {
    std::size_t compared = 0;
    for (ui::Json const& entry : listOf(MORPH_UI_EXPRESSIONS_CORPUS, "evaluate")) {
        ui::Json const& json = ui::testing::member(entry, "expr");
        auto const parsed = ui::parseExpression(json);
        if (!parsed || !json.is_object()) {
            continue;
        }
        std::string const text = R"({"view": {"kind": "text", "text": )" + written(json) + "}}";
        INFO(text);
        ui::DocumentSize const size = ui::documentSize(text);
        CHECK(size.largestExpression.path == "/view/text");
        CHECK(size.largestExpression.size == nodesOf(**parsed));
        ++compared;
    }
    CHECK(compared > 200);
}

// Mutation: read a list of commands as the operands of an `if`, or a query named `list` as a `list`.
TEST_CASE("ui document size: a command and a name are no expressions", "[ui][document][size]") {
    ui::DocumentSize const size = ui::documentSize(
        R"({"queries": {"list": {"model": "m", "action": "A"}},
            "state": {"if": {"init": [1, 2, 3, 4, 5, 6]}},
            "onMount": [{"if": [{"ref": "a"}, [{"set": "b", "value": {"fn": "add", "args": [1, 2]}}], [{"run": "c"}]]}],
            "view": {"kind": "text", "text": "x"}})");
    CHECK(size.largestExpression.path == "/onMount/0/if/1/0/value");
    CHECK(size.largestExpression.size == 3);
}

// Mutations: measure with the parser (a document over the bound has no size); keep only the deepest place.
TEST_CASE("ui document size: the nesting with the two deepest places, over the bound too", "[ui][document][size]") {
    std::string const text = R"({"a": [[1], {"b c/d": {}}], "s": "[[[[{\"", "e": [[2]]})";
    ui::DocumentSize const size = ui::documentSize(text);
    CHECK(size.bytes == text.size());
    CHECK(size.nesting == 4);
    REQUIRE(size.deepest.size() == 2);
    CHECK(size.deepest[0].path == "/a/1/b c~1d");
    CHECK(size.deepest[0].size == 4);
    CHECK(size.deepest[1].path == "/a/0");
    CHECK(size.deepest[1].size == 3);
    CHECK(size.largestExpression.size == 0);

    // Far over what the parser takes, and over what a pass that calls itself would survive.
    std::size_t const deep = 200'000;
    std::string const refused = std::string(deep, '[') + std::string(deep, ']');
    CHECK_FALSE(ui::parseJson(refused).has_value());
    CHECK(ui::documentSize(refused).nesting == deep);

    // A quote inside a string does not end it, nor does a backslash before the one that does.
    CHECK(ui::documentSize(R"({"s": "\"[[[", "a": [1]})").nesting == 2);
    CHECK(ui::documentSize(R"({"s": "\\", "a": [[1]]})").nesting == 3);

    // A text that ends early, or is none, is measured as far as it goes.
    CHECK(ui::documentSize(R"({"view": {"kind": "co)").nesting == 2);
    CHECK(ui::documentSize("").nesting == 0);
    CHECK(ui::documentSize("]]}").deepest.empty());
}

// Mutation: count an escape as one character of the text (the string does not end where it should).
TEST_CASE("ui document size: every document of the corpus nests as the loader's own count says",
          "[ui][document][size]") {
    for (ui::Json const& entry : listOf(MORPH_UI_DOCUMENTS_CORPUS, "invalid")) {
        std::string const text = written(entry);
        CHECK(ui::documentSize(text).nesting == ui::detail::nestingOf(text).deepest);
    }
}
