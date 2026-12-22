// SPDX-License-Identifier: Apache-2.0
//
// Sample receipt: a technician scans the reference on each arriving container, and the screen finds that sample
// among the samples the technician can see. A registered sample is received, or rejected with a reason; a sample in
// any other state is named with its state and nothing is offered. The scan field takes the focus back after each
// outcome. The samples received and rejected so far are listed beside, from the same query the lab's other screens
// read.

#include <cstdint>
#include <morph/table/query.hpp>
#include <string>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/sample_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::ButtonEmphasis;

// The samples whose state is one of the outcomes of a receipt.
ui::Handle<std::int64_t> countIn(ui::AnyHandle const& rows, std::string const& state) {
    auto const inState = ui::filter<SampleView>(rows, "candidate", [&state](ui::Handle<SampleView> const& sample) {
        return ui::eq(sample.at(&SampleView::state), state);
    });
    return ui::Handle<std::int64_t>::raw(ui::coalesce({ui::count(inState), std::int64_t{0}}).json());
}

// A message argument is never null: the banners are worded while hidden, before a scan has found anything.
ui::AnyHandle orEmpty(ui::AnyHandle const& value) { return ui::coalesce({value, ui::AnyHandle{std::string{}}}); }

}  // namespace

ui::Screen labReceiptScreen() {
    return ui::screen(std::string{kLabReceipt}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.receipt.title", "Receive samples"));
        auto const list = screen.model<SampleModel>("list", {.instance = ui::Instance::Private});
        auto const scanField = ui::element("scan");
        auto const rejectDialog = ui::element("rejectDialog");
        auto const typed = screen.state("typed", std::string{});
        auto const scanned = screen.state("scanned", std::string{});
        auto const reason = screen.state("reason", std::string{"Seal broken"});

        // The sample the scan names, found by its reference among the samples the caller can see.
        auto const lookup = screen.query<ListSamples>(
            "lookup", list, {{&ListSamples::query, lab::samplesWhere("reference", ui::obj({{"eq", scanned}}))}},
            {.when = !ui::isEmpty(scanned)});
        auto const found = ui::coalesce(
            {lookup.value().at(&morph::table::Page<SampleView>::rows), ui::AnyHandle{std::vector<std::string>{}}});
        auto const match = screen.let("match", ui::call("first", {found}));
        auto const sample = lab::openOn(screen, match.at("id"));
        auto const state = match.at("state");

        auto const handled = screen.query<ListSamples>(
            "handled", list,
            {{&ListSamples::query,
              lab::samplesWhere("state", ui::obj({{"oneOf", ui::list({"Received", "Rejected"})}}))}});
        auto const handledRows = handled.value().at(&morph::table::Page<SampleView>::rows);

        auto const receive = screen.mutation<ReceiveSample>(
            "receive", sample.model, {.concurrency = ui::Mode::Serial, .onSuccess = {ui::focus(scanField)}});
        auto const reject =
            screen.mutation<RejectSample>("reject", sample.model,
                                          {.body = {{&RejectSample::reason, reason}},
                                           .concurrency = ui::Mode::Serial,
                                           .onSuccess = {ui::close(rejectDialog), ui::focus(scanField)}});

        screen.status({.text = ui::format("{0} received", {countIn(handledRows, "Received")}), .tone = "ok"});
        screen.status({.text = ui::format("{0} rejected", {countIn(handledRows, "Rejected")}), .tone = "err"});

        auto const scan = ui::textInput({.value = typed,
                                         .label = ui::t("lims.lab.receipt.scan", "Scan a sample reference"),
                                         .placeholder = ui::t("lims.lab.receipt.waiting", "Waiting for scan…"),
                                         .onChange = ui::set(typed, ui::event()),
                                         .onSubmit = {ui::set(scanned, ui::call("trim", {ui::event()})),
                                                      ui::set(typed, std::string{})}})
                              .id(scanField)
                              .autofocus(true)
                              .testId("scan");
        auto const answered = !ui::isEmpty(scanned) && ui::engaged(lookup.value()) && !lookup.pending();
        auto const unknown = ui::banner({.tone = ui::AnyHandle{"err"},
                                         .text = ui::t("lims.lab.receipt.unknown",
                                                       "No sample you can see has the reference {$reference}.",
                                                       {{"reference", orEmpty(scanned)}})})
                                 .visible(answered && ui::isEmpty(found))
                                 .testId("unknown");
        auto const notWaiting = ui::banner({.tone = ui::AnyHandle{"info"},
                                            .text = ui::t("lims.lab.receipt.notWaiting", "{$reference} is {$state}.",
                                                          {{"reference", orEmpty(match.at("reference"))},
                                                           {"state", orEmpty(kit::statusWord<SampleState>(state))}})})
                                    .visible(ui::engaged(match) && ui::ne(state, "Registered"))
                                    .testId("notWaiting");
        auto const details = ui::text(
            {.text = ui::format("Client {0} · site {1} · registered {2}",
                                {match.at("clientId"), match.at("siteId"), kit::day(match.at("registeredAt"))}),
             .role = std::string{"muted"}});
        auto const card =
            ui::panel(
                {ui::row({ui::text({.text = match.at("reference"), .role = std::string{"section"}}).testId("sample"),
                          lab::stateBadge(state)},
                         {.gap = 1, .align = morph::ui::Align::Center}),
                 details,
                 ui::row({ui::button({.label = ui::t("lims.lab.receipt.reject", "Reject…"),
                                      .emphasis = ButtonEmphasis::DangerOutline,
                                      .onClick = ui::open(rejectDialog)})
                              .enabled(sample.ready && (ui::eq(state, "Registered") || ui::eq(state, "Received")))
                              .testId("reject"),
                          ui::button({.label = ui::t("lims.lab.receipt.receive", "Receive"),
                                      .emphasis = ButtonEmphasis::Primary,
                                      .onClick = ui::run(receive)})
                              .enabled(sample.ready && ui::eq(state, "Registered"))
                              .testId("receive")},
                         {.gap = 1, .justify = morph::ui::Justify::End})},
                {.padding = 2})
                .visible(ui::engaged(match))
                .testId("card");
        auto const reasons = ui::list({ui::obj({{"key", "Seal broken"}, {"label", "Seal broken"}}),
                                       ui::obj({{"key", "Container damaged"}, {"label", "Container damaged"}}),
                                       ui::obj({{"key", "Label does not match"}, {"label", "Label does not match"}})});
        auto const dialog =
            ui::dialog(rejectDialog,
                       {ui::select({.options = reasons,
                                    .selected = reason,
                                    .label = ui::t("lims.lab.receipt.reason", "Reason"),
                                    .onChoose = ui::set(reason, ui::event())})
                            .testId("rejectReason")},
                       {.title = ui::format("Reject {0}", {match.at("reference")}),
                        .cancel = ui::close(ui::self),
                        .actions = {{.id = "cancel", .label = "Cancel", .onClick = ui::close(ui::self)},
                                    {.id = "confirm",
                                     .label = ui::t("lims.lab.receipt.confirmReject", "Reject sample"),
                                     .emphasis = ButtonEmphasis::Danger,
                                     .onClick = ui::run(reject)}}})
                .testId("rejectDialog");
        auto const outcomes =
            ui::panel({ui::table(handledRows, {.key = ui::row(&SampleView::id), .columns = lab::queueColumns()})
                           .a11y("Received and rejected")
                           .testId("handled")},
                      {.title = ui::t("lims.lab.receipt.handled", "Received and rejected"), .padding = 2});
        return ui::column({lab::failureBanner({receive.error(), reject.error(), sample.open.error()}), scan, unknown,
                           notWaiting, card, outcomes, dialog},
                          {.gap = 2});
    });
}

}  // namespace lims::screens
