// SPDX-License-Identifier: Apache-2.0
//
// The two wire forms of an envelope's body: escaped, a JSON string holding the
// body's text, and raw, the JSON value itself. See "Raw JSON bodies" in
// docs/spec/core/wire.md. The first case is the one owner of the rule that the
// two forms agree.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <morph/core/wire.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace {

using morph::wire::BodyForm;
using morph::wire::Envelope;

constexpr std::array kForms{BodyForm::Escaped, BodyForm::Raw};

const char* formName(BodyForm form) {
    switch (form) {
        case BodyForm::Escaped:
            return "escaped";
        case BodyForm::Raw:
            return "raw";
        default:
            // Only for -Wswitch-default: both enumerators are handled above.
            return "?";
    }
}

// Compares every member; the assertion below fails the build when `Envelope`
// gains one this does not compare.
void requireSame(const Envelope& lhs, const Envelope& rhs) {
    static_assert(glz::reflect<Envelope>::size == 15, "Envelope gained or lost a member: compare it here.");
    CHECK(lhs.kind == rhs.kind);
    CHECK(lhs.callId == rhs.callId);
    CHECK(lhs.typeId == rhs.typeId);
    CHECK(lhs.contextKey == rhs.contextKey);
    CHECK(lhs.primary == rhs.primary);
    CHECK(lhs.shared == rhs.shared);
    CHECK(lhs.modelId == rhs.modelId);
    CHECK(lhs.modelType == rhs.modelType);
    CHECK(lhs.actionType == rhs.actionType);
    CHECK(lhs.body == rhs.body);
    CHECK(lhs.message == rhs.message);
    CHECK(lhs.session.principal == rhs.session.principal);
    CHECK(lhs.session.token == rhs.session.token);
    CHECK(lhs.session.requestId == rhs.session.requestId);
    CHECK(lhs.session.locale == rhs.session.locale);
    CHECK(lhs.session.metadata == rhs.session.metadata);
    CHECK(lhs.protocolVersion == rhs.protocolVersion);
    CHECK(lhs.cancelCallId == rhs.cancelCallId);
    REQUIRE(lhs.refusal.has_value() == rhs.refusal.has_value());
    if (lhs.refusal) {
        CHECK(lhs.refusal->code == rhs.refusal->code);
        REQUIRE(lhs.refusal->args.size() == rhs.refusal->args.size());
        for (std::size_t idx = 0; idx < lhs.refusal->args.size(); ++idx) {
            CHECK(lhs.refusal->args.at(idx).name == rhs.refusal->args.at(idx).name);
            CHECK(lhs.refusal->args.at(idx).value == rhs.refusal->args.at(idx).value);
        }
    }
}

// Bodies a raw connection writes raw, and bodies it must still write escaped.
std::vector<std::string> oneValueBodies() {
    return {
        R"({"rows":[{"id":1}]})",
        R"({ "a" : [1, 2] })",
        "[1,2,3]",
        "[]",
        "{}",
        "42",
        "-1.5e3",
        "true",
        "false",
        "null",
        R"({"s":"quote \" and backslash \\"})",
        R"({"c":"\u000b"})",
        "{\"n\":\"\xC3\xA9\"}",
        R"({"nested":{"deep":[[[{"x":null}]]]}})",
    };
}

std::vector<std::string> escapedOnlyBodies() {
    return {
        R"("abc")",
        R"("")",
        R"(1,"kind":"err")",
        R"({"a":1}{"b":2})",
        R"({"a":1},"callId":9)",
        R"( {"a":1})",
        R"({"a":1} )",
        "{\"a\":1}\n",
        "\t{\"a\":1}",
        "{\"a\":1}\r",
        "]",
        R"({"a":1}])",
        R"({"a":)",
        "abc",
        "\"unterminated",
        std::string{"{\"c\":\"\x0B\"}"},
        std::string{"{\"a\":1}\0", 8},
    };
}

std::vector<Envelope> everyKind() {
    std::vector<Envelope> envs;
    envs.push_back(morph::wire::makeRegister("T", "ctx"));
    envs.push_back(morph::wire::makeRegisterShared("T", "pk", "ctx"));
    envs.push_back(morph::wire::makeAttach("T", "pk", 3, "ctx"));
    envs.push_back(morph::wire::makeAssign("T", "pk", 3));
    envs.push_back(morph::wire::makeInstances("T"));
    envs.push_back(morph::wire::makeSchemas("T"));
    envs.push_back(morph::wire::makeDeregister(4));
    envs.push_back(morph::wire::makeHello());
    envs.push_back(morph::wire::makeOk(5, {}, 6));
    envs.push_back(morph::wire::makeErr("boom", 7));
    envs.push_back(morph::wire::makeRefusalErr(
        morph::model::ActionRefusal{"probe.taken", {{.name = "holder", .value = "Alice"}}, "taken"}, 8));
    envs.push_back(morph::wire::makeEvent(morph::wire::kChangesTopic, R"({"records":[{"record":"r"}]})"));
    envs.push_back(morph::wire::makeEvent(morph::wire::kResyncTopic, "{}"));
    envs.push_back(morph::wire::makeEvent("other", ""));
    auto cancel = morph::wire::makeCancel(9);
    cancel.callId = 10;
    cancel.session.principal = "alice";
    envs.push_back(cancel);
    for (std::string const& body : oneValueBodies()) {
        envs.push_back(morph::wire::makeOk(11, body));
        Envelope exec;
        exec.kind = "execute";
        exec.callId = 12;
        exec.modelId = 13;
        exec.modelType = "M";
        exec.actionType = "A";
        exec.body = body;
        exec.session.principal = "alice";
        exec.session.token = "tok";
        exec.session.requestId = "req";
        exec.session.locale = "fr-FR";
        exec.session.metadata["k"] = "v";
        envs.push_back(exec);
    }
    for (std::string const& body : escapedOnlyBodies()) {
        envs.push_back(morph::wire::makeOk(14, body));
    }
    return envs;
}

}  // namespace

TEST_CASE("wire body forms: both forms decode to the envelope encoded, for every kind and every body",
          "[wire][body-form][conformance]") {
    for (Envelope const& env : everyKind()) {
        INFO("kind: " << env.kind << ", body: " << env.body);
        Envelope const escaped = morph::wire::decode(morph::wire::encode(env, BodyForm::Escaped));
        Envelope const raw = morph::wire::decode(morph::wire::encode(env, BodyForm::Raw));
        requireSame(env, escaped);
        requireSame(env, raw);
        requireSame(escaped, raw);
    }
}

TEST_CASE("wire body forms: the raw form writes the body as the JSON value it holds", "[wire][body-form]") {
    auto const env = morph::wire::makeOk(7, R"({"rows":[{"id":1}]})");
    CHECK(morph::wire::encode(env, BodyForm::Escaped) ==
          R"({"kind":"ok","callId":7,"body":"{\"rows\":[{\"id\":1}]}"})");
    CHECK(morph::wire::encode(env, BodyForm::Raw) == R"({"kind":"ok","callId":7,"body":{"rows":[{"id":1}]}})");
    CHECK(morph::wire::encode(env) == morph::wire::encode(env, BodyForm::Escaped));

    auto const event = morph::wire::makeEvent(morph::wire::kChangesTopic, R"({"records":[]})");
    CHECK(
        morph::wire::encode(event, BodyForm::Raw).contains(R"("body":{"topic":"changes","payload":{"records":[]}})"));
}

TEST_CASE("wire body forms: a string body is always escaped", "[wire][body-form]") {
    for (BodyForm const form : kForms) {
        INFO("form: " << formName(form));
        auto const env = morph::wire::makeOk(1, R"("abc")");
        std::string const text = morph::wire::encode(env, form);
        CHECK(text.contains(R"("body":"\"abc\"")"));
        CHECK(morph::wire::decode(text).body == R"("abc")");
    }
}

TEST_CASE("wire body forms: a body that is not exactly one JSON value is always escaped", "[wire][body-form]") {
    for (std::string const& body : escapedOnlyBodies()) {
        INFO("body: " << body);
        auto const env = morph::wire::makeOk(1, body);
        // Byte for byte what the escaped form writes: the raw form adds nothing.
        CHECK(morph::wire::encode(env, BodyForm::Raw) == morph::wire::encode(env, BodyForm::Escaped));
        CHECK(morph::wire::decode(morph::wire::encode(env, BodyForm::Raw)).body == body);
    }
}

TEST_CASE("wire body forms: a body built to inject a key cannot change any other member", "[wire][body-form]") {
    auto env = morph::wire::makeOk(7, R"(1,"kind":"err","callId":9,"message":"injected","modelId":5)");
    Envelope const decoded = morph::wire::decode(morph::wire::encode(env, BodyForm::Raw));
    requireSame(env, decoded);
    CHECK(decoded.kind == "ok");
    CHECK(decoded.callId == 7);
    CHECK(decoded.message.empty());
    CHECK(decoded.modelId == 0);
}

TEST_CASE("wire body forms: an empty body is no key in either form, and null is a body", "[wire][body-form]") {
    auto const empty = morph::wire::makeOk(1);
    for (BodyForm const form : kForms) {
        INFO("form: " << formName(form));
        std::string const text = morph::wire::encode(empty, form);
        CHECK_FALSE(text.contains(R"("body")"));
        CHECK(morph::wire::decode(text).body.empty());
    }

    auto const null = morph::wire::makeOk(1, "null");
    CHECK(morph::wire::encode(null, BodyForm::Escaped).contains(R"("body":"null")"));
    CHECK(morph::wire::encode(null, BodyForm::Raw).contains(R"("body":null})"));
    for (BodyForm const form : kForms) {
        CHECK(morph::wire::decode(morph::wire::encode(null, form)).body == "null");
    }
}

TEST_CASE("wire body forms: decode keeps a raw body's text byte for byte", "[wire][body-form]") {
    CHECK(morph::wire::decode(R"({"kind":"ok","callId":1,"body":{ "a" : [1, 2] }})").body == R"({ "a" : [1, 2] })");
    // Whitespace around the value belongs to the envelope, not to the body.
    CHECK(morph::wire::decode(R"({"kind":"ok","callId":1,"body":  [1]  })").body == "[1]");
    CHECK(morph::wire::decode(R"({"kind":"ok","callId":1,"body":[1],"message":"m"})").body == "[1]");
    for (std::string_view const value : {"2", "-3.5", "true", "false", "null", "{}", "[]"}) {
        INFO("value: " << value);
        std::string const text = R"({"kind":"ok","callId":1,"body":)" + std::string{value} + "}";
        CHECK(morph::wire::decode(text).body == value);
    }
    // The escaped form of the same text decodes to the same body.
    CHECK(morph::wire::decode(R"({"kind":"ok","callId":1,"body":"{ \"a\" : [1, 2] }"})").body ==
          R"({ "a" : [1, 2] })");
}

TEST_CASE("wire body forms: kMaxEnvelopeBytes holds at the cap and one past it, in each form", "[wire][body-form]") {
    constexpr std::size_t kCap = morph::wire::kMaxEnvelopeBytes;
    for (BodyForm const form : kForms) {
        INFO("form: " << formName(form));
        // Spaces inside an array are kept, and need no escaping, so one byte
        // of padding is one byte of envelope in both forms.
        std::size_t const base = morph::wire::encode(morph::wire::makeOk(1, "[]"), form).size();
        auto const sized = [form, base](std::size_t total) {
            return morph::wire::encode(morph::wire::makeOk(1, "[" + std::string(total - base, ' ') + "]"), form);
        };
        std::string const atCap = sized(kCap);
        REQUIRE(atCap.size() == kCap);
        CHECK(morph::wire::decode(atCap).body.size() == kCap - base + 2);
        std::string const pastCap = sized(kCap + 1);
        REQUIRE(pastCap.size() == kCap + 1);
        CHECK_THROWS_AS(morph::wire::decode(pastCap), std::runtime_error);
    }

    // The cap bounds the bytes sent: a body under it raw can be over it
    // escaped, where each quote doubles.
    std::string body = "[";
    while (body.size() < (kCap / 4) * 3) {
        body += R"("",)";
    }
    body += R"("")";
    body += "]";
    auto const env = morph::wire::makeOk(1, body);
    std::string const raw = morph::wire::encode(env, BodyForm::Raw);
    std::string const escaped = morph::wire::encode(env, BodyForm::Escaped);
    REQUIRE(raw.size() <= kCap);
    REQUIRE(escaped.size() > kCap);
    CHECK(morph::wire::decode(raw).body == body);
    CHECK_THROWS_AS(morph::wire::decode(escaped), std::runtime_error);
}

namespace {

/// An array nested @p depth levels deep: `[[...]]`.
std::string nested(std::size_t depth) { return std::string(depth, '[') + std::string(depth, ']'); }

}  // namespace

TEST_CASE("wire body forms: a body nested past kMaxRawBodyDepth is written escaped, and one at it raw",
          "[wire][body-form][limits]") {
    constexpr std::size_t kDepth = morph::wire::kMaxRawBodyDepth;

    auto const atLimit = morph::wire::makeOk(1, nested(kDepth));
    std::string const atText = morph::wire::encode(atLimit, BodyForm::Raw);
    CHECK(atText.contains(R"("body":[[)"));
    CHECK(morph::wire::decode(atText).body == atLimit.body);

    auto const pastLimit = morph::wire::makeOk(1, nested(kDepth + 1));
    std::string const pastText = morph::wire::encode(pastLimit, BodyForm::Raw);
    CHECK(pastText == morph::wire::encode(pastLimit, BodyForm::Escaped));
    CHECK(morph::wire::decode(pastText).body == pastLimit.body);

    // Far past it, under the size cap: counted without recursion, so it is
    // written escaped rather than exhausting the stack.
    auto const deep = morph::wire::makeOk(1, nested(std::size_t{1} << 20));
    std::string const deepText = morph::wire::encode(deep, BodyForm::Raw);
    CHECK(deepText == morph::wire::encode(deep, BodyForm::Escaped));
    CHECK(morph::wire::decode(deepText).body.size() == deep.body.size());

    // Brackets inside strings are text, not nesting.
    std::string const quoted = R"(["\")" + std::string(kDepth * 2, '[') + R"("])";
    CHECK(morph::wire::encode(morph::wire::makeOk(1, quoted), BodyForm::Raw).contains(R"("body":["\")"));
}

TEST_CASE("wire body forms: decode refuses a raw body nested past kMaxRawBodyDepth", "[wire][body-form][limits]") {
    constexpr std::size_t kDepth = morph::wire::kMaxRawBodyDepth;
    auto const envelope = [](std::size_t depth) { return R"({"kind":"ok","callId":1,"body":)" + nested(depth) + "}"; };
    CHECK(morph::wire::decode(envelope(kDepth)).body == nested(kDepth));
    CHECK_THROWS(morph::wire::decode(envelope(kDepth + 1)));
    CHECK_THROWS(morph::wire::decode(envelope(std::size_t{1} << 20)));
}

TEST_CASE("wire body forms: decode drops whitespace after a raw scalar and refuses a raw body that is not one value",
          "[wire][body-form]") {
    CHECK(morph::wire::decode(R"({"kind":"ok","callId":1,"body":true })").body == "true");
    CHECK(morph::wire::decode(R"({"kind":"ok","callId":1,"body":-1 })").body == "-1");
    CHECK(morph::wire::decode("{\"kind\":\"ok\",\"callId\":1,\"body\":2\t\n,\"message\":\"m\"}").body == "2");
    CHECK_THROWS(morph::wire::decode(R"({"kind":"ok","callId":1,"body":tru})"));
    CHECK_THROWS(morph::wire::decode(R"({"kind":"ok","callId":1,"body":,"message":"m"})"));
    CHECK_THROWS(morph::wire::decode(R"({"kind":"ok","callId":1,"body":})"));
    CHECK_THROWS(morph::wire::decode(R"({"kind":"ok","callId":1,"body":)"));
    CHECK_THROWS(morph::wire::decode(R"({"kind":"ok","callId":1,"body":{"a":1)"));
}
