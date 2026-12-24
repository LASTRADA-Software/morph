// SPDX-License-Identifier: Apache-2.0
//
// wire::encode's write-failure arm, reachable only through WireCodecOps.

#include <catch2/catch_test_macros.hpp>
#include <morph/core/detail/utf8_validator.hpp>
#include <morph/core/wire.hpp>
#include <string>
#include <utility>
#include <vector>

using morph::wire::Envelope;
using morph::wire::WireCodecOps;

TEST_CASE("No Envelope value can drive glz::write to fail", "[wire][encode]") {
    // Pins the premise the seam rests on, so it is checked rather than
    // asserted in a comment. If glaze ever starts rejecting one of these, this
    // fails and the seam's rationale needs revisiting.
    const auto encodes = [](std::string kind) {
        Envelope env;
        env.kind = std::move(kind);
        std::string out;
        return !glz::write<morph::wire::detail::EscapingWriteOpts{}>(env, out);
    };

    CHECK(encodes("execute"));
    CHECK(encodes(std::string("\x80", 1)));              // lone continuation byte
    CHECK(encodes(std::string("\xC3", 1)));              // truncated 2-byte sequence
    CHECK(encodes(std::string("\xE0\x80\xAF", 3)));      // overlong encoding
    CHECK(encodes(std::string("\xED\xA0\x80", 3)));      // UTF-16 surrogate
    CHECK(encodes(std::string("\xF5\x80\x80\x80", 4)));  // out of Unicode range
    CHECK(encodes(std::string("a\0b", 3)));              // embedded NUL
    CHECK(encodes(std::string("\x0B", 1)));              // raw control byte
}

TEST_CASE("encode throws when the write strategy fails", "[wire][encode]") {
    WireCodecOps failing;
    failing.writeEnvelope = [](const Envelope&, morph::wire::BodyForm, std::string&) {
        return glz::error_ctx{.count = 0, .ec = glz::error_code::invalid_variant_object};
    };

    Envelope env;
    env.kind = "execute";
    CHECK_THROWS_AS(morph::wire::encode(env, failing), std::runtime_error);
    // The raw form goes through the same strategy and the same throw.
    env.body = R"({"a":1})";
    CHECK_THROWS_AS(morph::wire::encode(env, morph::wire::BodyForm::Raw, failing), std::runtime_error);
}

TEST_CASE("encode's default strategy is the real writer", "[wire][encode]") {
    // The seam must not change behaviour for an ordinary caller: the
    // defaulted-argument form and the explicitly-defaulted form agree, and
    // both produce re-decodable JSON.
    Envelope env;
    env.kind = "execute";
    env.callId = 7;
    env.modelType = "EchoModel";

    const auto viaDefault = morph::wire::encode(env);
    const auto viaExplicit = morph::wire::encode(env, morph::wire::defaultWireCodecOps());
    CHECK(viaDefault == viaExplicit);

    const auto roundTripped = morph::wire::decode(viaDefault);
    CHECK(roundTripped.kind == "execute");
    CHECK(roundTripped.callId == 7);
    CHECK(roundTripped.modelType == "EchoModel");
}

TEST_CASE("Repairing text keeps every valid sequence and replaces each byte that belongs to none", "[wire][encode]") {
    using morph::wire::detail::isValidUtf8;
    using morph::wire::detail::repairUtf8;
    std::string const mark = "\xEF\xBF\xBD";
    std::vector<std::pair<std::string, std::string>> const cases{
        {"", ""},
        {"plain", "plain"},
        // The first and last code point of each length, and those around the surrogates.
        {"\xC2\x80\xDF\xBF", "\xC2\x80\xDF\xBF"},
        {"\xE0\xA0\x80\xEF\xBF\xBF", "\xE0\xA0\x80\xEF\xBF\xBF"},
        {"\xED\x9F\xBF\xEE\x80\x80", "\xED\x9F\xBF\xEE\x80\x80"},
        {"\xF0\x90\x80\x80\xF4\x8F\xBF\xBF", "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF"},
        // Overlong forms, a surrogate half, and one past U+10FFFF.
        {"\xC1\xBF", mark + mark},
        {"\xE0\x9F\xBF", mark + mark + mark},
        {"\xF0\x8F\xBF\xBF", mark + mark + mark + mark},
        {"\xED\xA0\x80", mark + mark + mark},
        {"\xED\xBF\xBF", mark + mark + mark},
        {"\xF4\x90\x80\x80", mark + mark + mark + mark},
        // Bytes that start nothing, and sequences cut short by a letter or by the end.
        {"\x80", mark},
        {"\xF5", mark},
        {"\xFF", mark},
        {std::string{"\xE2\x82"} + "a", mark + mark + "a"},
        {std::string{"a\xE2\x82"}, "a" + mark + mark},
    };
    for (auto const& [text, repaired] : cases) {
        INFO("repaired: " << repaired);
        CHECK(repairUtf8(text) == repaired);
        CHECK(isValidUtf8(repaired));
        CHECK(isValidUtf8(text) == (text == repaired));
    }
}
