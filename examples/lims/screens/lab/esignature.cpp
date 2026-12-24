// SPDX-License-Identifier: Apache-2.0
//
// The e-signature on `SigningModel`. Opened with a `record` param, as an opener shows it in a dialog, the screen is
// the signature itself: its fields, with Cancel and Sign as head actions the dialog's footer shows, and a signature
// returns its meaning to the opener. Opened on its own it names the record to sign in a field, lists the record's
// signatures, and sets the caller's signing password. The screen never judges a password: it sends it, and shows the
// model's refusal, which says how many attempts are left.

#include <optional>
#include <string>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/org/dto/signature_dto.hpp"
#include "lims/org/models/signing_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::ButtonEmphasis;
using Text = ui::Handle<std::string>;

ui::Node meaningField(ui::Handle<std::string> const& meaning) {
    auto const options =
        ui::list({ui::obj({{"key", "Approved"}, {"label", ui::t("lims.lab.esignature.approved", "Approved")}}),
                  ui::obj({{"key", "Reviewed"}, {"label", ui::t("lims.lab.esignature.reviewed", "Reviewed")}}),
                  ui::obj({{"key", "Authored"}, {"label", ui::t("lims.lab.esignature.authored", "Authored")}})});
    return ui::select({.options = options,
                       .selected = meaning,
                       .label = ui::t("lims.lab.esignature.meaning", "Meaning"),
                       .onChoose = ui::set(meaning, ui::event())})
        .required(true)
        .testId("meaning");
}

ui::Node textField(ui::Handle<std::string> const& value, Text const& label, std::string const& testId,
                   ui::AnyHandle const& mode = {}) {
    return ui::textInput({.value = value, .label = label, .mode = mode, .onChange = ui::set(value, ui::event())})
        .required(true)
        .testId(testId);
}

}  // namespace

ui::Screen labESignatureScreen() {
    return ui::screen(std::string{kLabESignature}, [](ui::Scope& screen) {
        auto const param = screen.param<std::optional<std::string>>("record");
        auto const called = ui::engaged(param);
        kit::pageHead(screen, "lab",
                      ui::cond(called, ui::t("lims.lab.esignature.signTitle", "Sign to approve"),
                               ui::t("lims.lab.esignature.title", "E-signature")));
        auto const signing = screen.model<SigningModel>("signing");
        auto const typed = screen.state("recordText", std::string{});
        auto const record = ui::Handle<std::string>{screen.let("target", ui::coalesce({param, typed}))};
        auto const meaning = screen.state("meaning", std::string{"Approved"});
        auto const reason = screen.state("reason", std::string{});
        auto const password = screen.state("password", std::string{});
        auto const done = screen.state("done", false);
        auto const current = screen.state("current", std::string{});
        auto const next = screen.state("next", std::string{});

        auto const status = screen.query<GetSigningStatus>("status", signing);
        auto const signatures = screen.query<ListSignatures>(
            "signatures", signing, {{&ListSignatures::record, record}}, {.when = !ui::isEmpty(record)});
        // Whatever the answer, the password typed for it is gone: a refused one is not tried twice by accident.
        auto const sign = screen.mutation<SignRecord>(
            "sign", signing,
            {.body = {{&SignRecord::record, record},
                      // The choice is the enumerator's wire name, which the action reads as the meaning.
                      {&SignRecord::meaning, ui::AnyHandle{meaning}},
                      {&SignRecord::reason, reason},
                      {&SignRecord::password, password}},
             .concurrency = ui::Mode::Serial,
             .onSuccess = {ui::set(password, std::string{}),
                           ui::ifThen(called, {ui::returnWith(meaning)}, {ui::set(done, true)})},
             .onError = {ui::set(password, std::string{})}});
        auto const setPassword = screen.mutation<SetSigningPassword>(
            "setPassword", signing,
            {.body = {{&SetSigningPassword::current, current}, {&SetSigningPassword::next, next}},
             .concurrency = ui::Mode::Serial,
             .onSuccess = {ui::set(current, std::string{}), ui::set(next, std::string{})},
             // Neither password outlives a refusal.
             .onError = {ui::set(current, std::string{}), ui::set(next, std::string{})}});

        auto const hasPassword = ui::Handle<bool>{status.value().at(&SigningStatusView::hasPassword)};
        auto const locked = ui::Handle<bool>{status.value().at(&SigningStatusView::locked)};
        auto const canSign = !ui::isEmpty(record) && !ui::isEmpty(reason) && !ui::isEmpty(password) && !locked;

        screen.action({.id = "cancel",
                       .label = ui::t("lims.lab.esignature.cancel", "Cancel"),
                       .visible = called,
                       .onClick = {ui::close(ui::self)}});
        screen.action({.id = "sign",
                       .label = ui::t("lims.lab.esignature.sign", "Sign"),
                       .emphasis = ButtonEmphasis::Primary,
                       .enabled = canSign,
                       .visible = called,
                       .onClick = ui::run(sign)});

        auto const statusText =
            ui::text({.text = ui::cond(
                          locked, ui::t("lims.lab.esignature.locked", "Signing is locked. A supervisor resets it."),
                          ui::cond(hasPassword,
                                   ui::t("lims.lab.esignature.status", "{$left} of {$total} attempts left.",
                                         {{"left", status.value().at(&SigningStatusView::attemptsLeft)},
                                          {"total", ui::AnyHandle{kSigningAttempts}}}),
                                   ui::t("lims.lab.esignature.noPassword", "You have no signing password yet.")))})
                .testId("status");
        ui::Nodes const fields{
            kit::refusalBanner(sign.refusal()).testId("signRefusal"),
            statusText,
            ui::text({.text = record}).visible(called).testId("calledRecord"),
            textField(typed, ui::t("lims.lab.esignature.record", "Record"), "record").visible(!called),
            meaningField(meaning),
            textField(reason, ui::t("lims.lab.esignature.reason", "Reason"), "reason", ui::AnyHandle{"multiline"}),
            textField(password, ui::t("lims.lab.esignature.password", "Signing password"), "password",
                      ui::AnyHandle{"password"}),
            ui::button({.label = ui::t("lims.lab.esignature.sign", "Sign"),
                        .emphasis = ButtonEmphasis::Primary,
                        .onClick = ui::run(sign)})
                .enabled(canSign)
                .visible(!called)
                .testId("sign"),
            ui::banner({.tone = ui::AnyHandle{"ok"}, .text = ui::t("lims.lab.esignature.signed", "Signed.")})
                .visible(done)
                .testId("signed"),
        };
        auto const signPanel =
            ui::panel({ui::column(fields, {.gap = 2})},
                      {.title = ui::t("lims.lab.esignature.note",
                                      "Your signature is stored with the record and cannot be removed."),
                       .padding = 2});
        auto const listPanel =
            ui::panel({ui::table(signatures.value().at(&ListSignaturesResult::signatures),
                                 {.key = ui::row(&SignatureView::id),
                                  .columns = {{.name = "signer",
                                               .label = ui::t("lims.lab.esignature.signer", "Signer"),
                                               .cell = lab::cell("signerName")},
                                              {.name = "meaning",
                                               .label = ui::t("lims.lab.esignature.meaning", "Meaning"),
                                               .cell = lab::cell("meaning")},
                                              {.name = "reason",
                                               .label = ui::t("lims.lab.esignature.reason", "Reason"),
                                               .cell = lab::cell("reason")},
                                              {.name = "signedAt",
                                               .label = ui::t("lims.lab.esignature.signedAt", "Signed at"),
                                               .cell = ui::text({.text = kit::day(ui::row("signedAt"))})}},
                                  .empty = {ui::emptyState({.title = ui::t("lims.lab.esignature.none",
                                                                           "Nobody has signed this record yet.")})}})
                           .a11y("Signatures")
                           .testId("signatures")},
                      {.title = ui::t("lims.lab.esignature.signatures", "Signatures"), .padding = 2})
                .visible(!called && !ui::isEmpty(record));
        auto const passwordPanel =
            ui::panel(
                {kit::refusalBanner(setPassword.refusal()).testId("passwordRefusal"),
                 textField(current, ui::t("lims.lab.esignature.current", "Current password"), "current",
                           ui::AnyHandle{"password"})
                     .visible(hasPassword),
                 textField(next, ui::t("lims.lab.esignature.next", "New password"), "next", ui::AnyHandle{"password"}),
                 ui::button({.label = ui::t("lims.lab.esignature.setPassword", "Set password"),
                             .onClick = ui::run(setPassword)})
                     .enabled(!ui::isEmpty(next) && !locked)
                     .testId("setPassword")},
                {.title = ui::t("lims.lab.esignature.passwordTitle", "Signing password"), .padding = 2})
                .visible(!called);
        return ui::column(
            {lab::failureBanner({status.error(), signatures.error()}), signPanel, listPanel, passwordPanel},
            {.gap = 2});
    });
}

}  // namespace lims::screens
