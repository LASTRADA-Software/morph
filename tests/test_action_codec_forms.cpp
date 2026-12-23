// SPDX-License-Identifier: Apache-2.0
//
// An action's codecs are written once and defined in one of two places: inline in the trait specialisation
// (BRIDGE_REGISTER_ACTION) or in the registering translation unit (BRIDGE_DECLARE_ACTION with
// BRIDGE_REGISTER_ACTION_SOURCE). Both forms must write the same bytes for the same values and read the same values
// from the same bytes, including where a codec refuses its input. This file calls the declared action's codecs, whose
// definitions live in action_codec_forms_source.cpp.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/core/bridge.hpp>
#include <morph/core/registry.hpp>
#include <morph/util/rational.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "action_codec_forms.hpp"

BRIDGE_REGISTER_ACTION(CodecFormsModel, CodecFormsInlineAction, "CodecFormsInline")

namespace {

using Declared = morph::model::ActionTraits<CodecFormsDeclaredAction>;
using Inline = morph::model::ActionTraits<CodecFormsInlineAction>;
using morph::math::DecimalPlaces;
using morph::math::Denominator;
using morph::math::Numerator;
using morph::math::Rational;
using morph::model::detail::ParseError;

// A control byte and a quote: the escaping writer is what makes these round-trip.
std::string awkwardText() { return std::string{"a\"b"} + static_cast<char>(0x01) + "c\\d"; }

template <typename Traits>
std::string parseErrorOf(std::string_view bytes, bool result) {
    try {
        if (result) {
            static_cast<void>(Traits::resultFromJson(bytes));
        } else {
            static_cast<void>(Traits::fromJson(bytes));
        }
    } catch (const ParseError& error) {
        return error.what();
    }
    return "<no error>";
}

}  // namespace

TEST_CASE("action codec forms: declared and inline codecs write the same action bytes", "[registry][codec_forms]") {
    Rational const amount{Numerator{5}, Denominator{2}, DecimalPlaces{2}};
    std::string const declared = Declared::toJson(
        CodecFormsDeclaredAction{.text = awkwardText(), .count = -7, .tags = {"x", ""}, .amount = amount});
    std::string const inlined = Inline::toJson(
        CodecFormsInlineAction{.text = awkwardText(), .count = -7, .tags = {"x", ""}, .amount = amount});
    CHECK(declared == inlined);
    CHECK_FALSE(declared.contains(static_cast<char>(0x01)));
}

TEST_CASE("action codec forms: declared and inline codecs read the same action from the same bytes",
          "[registry][codec_forms]") {
    std::string const bytes =
        Inline::toJson(CodecFormsInlineAction{.text = awkwardText(),
                                              .count = 42,
                                              .tags = {"a", "b"},
                                              .amount = Rational{Numerator{1}, Denominator{3}, DecimalPlaces{4}}});
    // An unknown key is ignored by both.
    std::string const withUnknown = bytes.substr(0, bytes.size() - 1) + R"(,"later":true})";
    auto const declared = Declared::fromJson(withUnknown);
    auto const inlined = Inline::fromJson(withUnknown);
    CHECK(declared.text == awkwardText());
    CHECK(declared.text == inlined.text);
    CHECK(declared.count == inlined.count);
    CHECK(declared.tags == inlined.tags);
    CHECK(Declared::toJson(declared) == bytes);
    CHECK(Inline::toJson(inlined) == bytes);
}

TEST_CASE("action codec forms: declared and inline codecs agree on result bytes both ways",
          "[registry][codec_forms]") {
    std::string const declared =
        Declared::resultToJson(CodecFormsDeclaredResult{.echoed = awkwardText(), .total = 1LL << 40, .parts = {1, 2}});
    std::string const inlined =
        Inline::resultToJson(CodecFormsInlineResult{.echoed = awkwardText(), .total = 1LL << 40, .parts = {1, 2}});
    CHECK(declared == inlined);
    auto const fromDeclared = Declared::resultFromJson(inlined);
    auto const fromInline = Inline::resultFromJson(declared);
    CHECK(fromDeclared.echoed == fromInline.echoed);
    CHECK(fromDeclared.total == fromInline.total);
    CHECK(fromDeclared.parts == fromInline.parts);
    CHECK(Declared::resultToJson(fromDeclared) == declared);
}

TEST_CASE("action codec forms: declared and inline codecs refuse the same input with the same error",
          "[registry][codec_forms]") {
    // Not JSON at all, the wrong type for a member, and a Rational the reader would have to clamp.
    for (std::string_view const bytes : {std::string_view{R"({"text":)"}, std::string_view{R"({"count":"seven"})"},
                                         std::string_view{R"({"amount":{"num":5,"den":0,"dp":2}})"}}) {
        INFO(bytes);
        std::string const declared = parseErrorOf<Declared>(bytes, false);
        CHECK(declared != "<no error>");
        CHECK(declared == parseErrorOf<Inline>(bytes, false));
    }
    std::string_view const badResult = R"({"total":"many"})";
    std::string const declared = parseErrorOf<Declared>(badResult, true);
    CHECK(declared != "<no error>");
    CHECK(declared == parseErrorOf<Inline>(badResult, true));
}
