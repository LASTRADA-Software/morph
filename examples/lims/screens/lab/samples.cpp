// SPDX-License-Identifier: Apache-2.0
//
// The sample list: every sample the caller can see, in a table whose sort, filters and pages the table engine works
// on the server, through `ListSamples`. Choosing a row attaches the sample's keyed instance; the bar above the table
// receives a registered sample or opens the chosen one's lifecycle. A receipt answers the sample as it now is, and its
// declared effect refreshes the table.

#include <string>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims_screens.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;

}  // namespace

ui::Screen labSamplesScreen() {
    return ui::screen(std::string{kLabSamples}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.samples.title", "Samples"));
        auto const list = screen.model<SampleModel>("list", {.instance = ui::Instance::Private});
        auto const table = ui::element("sampleTable");
        auto const chosen = screen.let("chosen", ui::call("first", {table.selection()}));
        auto const sample = lab::openOn(screen, chosen);
        auto const current = screen.query<GetSample>("current", sample.model, {}, {.when = sample.ready});
        auto const receive =
            screen.mutation<ReceiveSample>("receive", sample.model, {.concurrency = ui::Mode::Serial});
        auto const view = current.value();
        auto const lifecycle = [](ui::AnyHandle const& sampleId) {
            return ui::navigate(std::string{kLifecycle}, {.params = ui::obj({{"sampleId", sampleId}})});
        };
        screen.action({.id = "register",
                       .label = ui::t("lims.lab.samples.register", "Register sample"),
                       .emphasis = morph::ui::ButtonEmphasis::Primary,
                       .onClick = ui::navigate(std::string{kRegister})});
        auto const chosenLine = ui::row(
            {ui::text({.text = view.at(&SampleView::reference), .role = std::string{"section"}}).testId("chosen"),
             lab::stateBadge(view.at(&SampleView::state)).testId("chosenState")},
            {.gap = 1, .align = morph::ui::Align::Center});
        return ui::column(
                   {lab::failureBanner({receive.error(), sample.open.error(), current.error()}),
                    ui::row(
                        {chosenLine.visible(ui::engaged(view) && sample.ready).sizing(ui::stretch()),
                         ui::button(
                             {.label = ui::t("lims.lab.samples.receive", "Receive"), .onClick = ui::run(receive)})
                             .enabled(sample.ready && ui::eq(view.at(&SampleView::state), "Registered"))
                             .testId("receive"),
                         ui::button({.label = ui::t("lims.lab.samples.open", "Open"), .onClick = lifecycle(chosen)})
                             .enabled(ui::engaged(chosen))
                             .testId("open")},
                        {.gap = 1, .align = morph::ui::Align::Center}),
                    ui::dataTable<ListSamples>(
                        list, {},
                        {.key = ui::row(&SampleView::id),
                         .columns = lab::queueColumns(),
                         .selectionMode = ui::Selection::Single,
                         .mode = ui::TableMode::Server,
                         .onActivate = {lifecycle(ui::row(&SampleView::id))},
                         .empty = {ui::emptyState(
                             {.title = ui::t("lims.lab.samples.none", "No samples"),
                              .text = ui::t("lims.lab.samples.noneText",
                                            "Registered samples at your sites are listed here.")})}})
                        .id(table)
                        .a11y("Samples")
                        .testId("samples")},
                   {.gap = 2})
            .sizing(ui::stretch(), ui::stretch());
    });
}

}  // namespace lims::screens
