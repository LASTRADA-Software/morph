// SPDX-License-Identifier: Apache-2.0
//
// The e-signature on the screen harness, over the rung's test database: the screen sends the password and shows the
// model's answer; the signature, the count of wrong attempts and the password itself live in `SigningModel`.

#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <map>
#include <morph/client/source.hpp>
#include <morph/ui/chat/screen_tools.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/value.hpp>
#include <set>
#include <string>
#include <testkit/screen_harness.hpp>
#include <utility>
#include <vector>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/org/dto/signature_dto.hpp"
#include "lims/org/models/signing_model.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::client::LocalSetup;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using morph::ui::ParamMap;
using namespace lims::screens::test;

constexpr char const* kPassword = "correct horse";

// Passwords set from here on are stored at a low iteration count, so each check stays quick; see test_signing.cpp.
ScreenHarness eSignature(std::string user, ParamMap params = {}) {
    lims::SigningModel::useIterations(1'000);
    return ScreenHarness{limsApp(), std::string{lims::screens::kLabESignature}, RigMode::Local, std::move(params),
                         LocalSetup{.db = {}, .user = std::move(user)}};
}

void setPasswordOf(std::string const& principal) {
    lims::SigningModel::useIterations(1'000);
    lims::test::ScopedPrincipal const scoped{principal};
    lims::SigningModel signing;
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
}

std::size_t storedSignatures(std::string const& record) {
    lims::test::ScopedPrincipal const scoped{"tech"};
    lims::SigningModel signing;
    return signing.execute(lims::ListSignatures{.record = record}).signatures.size();
}

}  // namespace

// Mutation: sign on the screen without the model (a stored signature never appears), or keep the refused password in
// its field.
TEST_CASE("lims lab e-signature: a wrong password is refused by the model with the attempts left, the right one signs",
          "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(lims::test::grant("anna", lims::LimsRole::Verifier));
    setPasswordOf("anna");
    ScreenHarness harness = eSignature("anna");
    REQUIRE(harness.waitForText("status", "5 of 5 attempts left."));
    harness.edit("record", "WS-7");
    harness.edit("reason", "Within specification");
    harness.edit("password", "not it");
    REQUIRE(clickWhenEnabled(harness, "sign"));
    bool const refused = harness.waitFor(
        [&harness] { return prop(harness, "Banner", "signRefusal", "text").contains("4 attempts left"); });
    INFO("refusal: " << prop(harness, "Banner", "signRefusal", "text"));
    CHECK(refused);
    // The status line is not re-read on a refusal: a refused action announces no change. The banner carries the count.
    CHECK(prop(harness, "TextInput", "password", "value").empty());
    CHECK(harness.waitFor([&harness] { return prop(harness, "Button", "sign", "enabled") == "false"; }));
    CHECK(storedSignatures("WS-7") == 0U);

    harness.edit("password", kPassword);
    REQUIRE(clickWhenEnabled(harness, "sign"));
    bool const signedIt = harness.waitFor([] { return storedSignatures("WS-7") == 1U; });
    CHECK(signedIt);
    CHECK(harness.waitFor([&harness] { return prop(harness, "Banner", "signed", "visible") != "false"; }));
    CHECK(harness.waitForText("status", "5 of 5 attempts left."));
    // The signature is listed, its cells drawn, before the problems are read.
    CHECK(harness.waitFor([&harness] {
        auto const table = harness.find("Table", "signatures");
        return table.has_value() && !harness.backend().children(*table).empty();
    }));
    harness.settle();
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutation: show the signing button to a person with no password, and let the screen judge it (the model refuses).
TEST_CASE("lims lab e-signature: a person sets their signing password on the screen", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    ScreenHarness harness = eSignature("ben");
    REQUIRE(harness.waitForText("status", "You have no signing password yet."));
    bool const currentShown = harness.find("TextInput", "current").has_value() &&
                              prop(harness, "TextInput", "current", "visible") != "false";
    CHECK_FALSE(currentShown);
    harness.edit("next", kPassword);
    REQUIRE(clickWhenEnabled(harness, "setPassword"));
    CHECK(harness.waitForText("status", "5 of 5 attempts left."));
    lims::test::ScopedPrincipal const ben{"ben"};
    lims::SigningModel signing;
    CHECK(signing.execute(lims::GetSigningStatus{}).hasPassword);
}

// Opened for a record, the screen is the signature alone: its record is the param's, and Sign is a head action.
TEST_CASE("lims lab e-signature: opened for a record, it signs that record from its head", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(lims::test::grant("anna", lims::LimsRole::Verifier));
    setPasswordOf("anna");
    ScreenHarness harness = eSignature("anna", ParamMap{{"record", morph::ui::Value{std::string{"WS-9"}}}});
    REQUIRE(harness.waitForText("calledRecord", "WS-9"));
    bool const bodySignShown =
        harness.find("Button", "sign").has_value() && prop(harness, "Button", "sign", "visible") != "false";
    CHECK_FALSE(bodySignShown);
    harness.edit("reason", "Reviewed the worksheet");
    harness.edit("password", kPassword);
    REQUIRE(clickWhenEnabled(harness, "head_action_sign"));
    bool const signedIt = harness.waitFor([] { return storedSignatures("WS-9") == 1U; });
    reportProblems(harness);
    CHECK(signedIt);
}

// Mutation: clear only the current password on a refusal (the new one stays in the field).
TEST_CASE("lims lab e-signature: a refused password change leaves neither password in the fields",
          "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    setPasswordOf("anna");
    ScreenHarness harness = eSignature("anna");
    REQUIRE(harness.waitForText("status", "5 of 5 attempts left."));
    REQUIRE(harness.waitFor([&harness] { return harness.find("TextInput", "current").has_value(); }));
    harness.edit("current", "not the current one");
    harness.edit("next", "the new password");
    REQUIRE(clickWhenEnabled(harness, "setPassword"));
    bool const refused = harness.waitFor(
        [&harness] { return prop(harness, "Banner", "passwordRefusal", "text").contains("4 attempts left"); });
    INFO("refusal: " << prop(harness, "Banner", "passwordRefusal", "text"));
    CHECK(refused);
    // An input's value prop is what the screen last drew, not what was typed, so the state is read through the button
    // it enables: Set password waits for a new password.
    CHECK(harness.waitFor([&harness] {
        return prop(harness, "TextInput", "current", "value").empty() &&
               prop(harness, "TextInput", "next", "value").empty();
    }));
    CHECK(harness.waitFor([&harness] { return prop(harness, "Button", "setPassword", "enabled") == "false"; }));
}

// The actions that carry a password are credential actions: a chat model is never handed one as a tool, so a password
// never reaches a provider and no model signs for the user. Without the catalog's facts the same screen offers both,
// which is what the facts withhold.
TEST_CASE("lims lab e-signature: no chat tool is offered for an action that sends a password", "[lims-screens][lab]") {
    auto const emitted = lims::screens::labESignatureScreen().write();
    REQUIRE(emitted.has_value());
    if (!emitted) {
        return;
    }
    auto const document = morph::ui::loadDocumentText(emitted->text);
    REQUIRE(document.has_value());
    if (!document) {
        return;
    }
    std::vector<morph::ui::chat::ModelRef> models;
    std::uint64_t instance = 1;
    for (morph::ui::ModelDecl const& model : document->scope.models) {
        models.push_back({.path = model.path,
                          .alias = model.name,
                          .modelType = model.type,
                          .instanceId = instance++,
                          .primary = ""});
    }
    auto const& actions = emitted->facts.actions;
    std::set<std::string, std::less<>> permitted;
    for (auto const& [action, info] : actions) {
        permitted.insert(action);
    }
    CHECK(actions.at("SignRecord").credential);
    CHECK(actions.at("SetSigningPassword").credential);
    auto const offers = [](std::vector<morph::ui::chat::BoundTool> const& tools, std::string_view action) {
        return std::ranges::any_of(tools,
                                   [action](morph::ui::chat::BoundTool const& tool) { return tool.action == action; });
    };
    std::map<std::string, morph::ui::Json, std::less<>> const schemas;
    auto const tools = morph::ui::chat::screenTools(*document, models, permitted, schemas, &actions);
    CHECK(offers(tools, "GetSigningStatus"));
    CHECK_FALSE(offers(tools, "SignRecord"));
    CHECK_FALSE(offers(tools, "SetSigningPassword"));
    auto const unfiltered = morph::ui::chat::screenTools(*document, models, permitted, schemas, nullptr);
    CHECK(offers(unfiltered, "SignRecord"));
    CHECK(offers(unfiltered, "SetSigningPassword"));
}
