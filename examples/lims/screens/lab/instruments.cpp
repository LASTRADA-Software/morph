// SPDX-License-Identifier: Apache-2.0
//
// The instruments beside the record of the one chosen: its details, its log and its bookings, each a read of
// `InstrumentModel`. Logging maintenance, recording a calibration and taking the instrument out of service or back are
// one dialog, which asks for a note and runs the chosen action. Every write is the model's own action: the
// instrument's state, its next calibration and its log come back through the declared effects, never from what the
// screen assumed. A calibration falls due by the clock, which `InstrumentModel` declares, so its badge changes on its
// own.

#include <cstdint>
#include <optional>
#include <string>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/instrument_dto.hpp"
#include "lims/lab/models/instrument_model.hpp"
#include "lims/org/dto/company_dto.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::ButtonEmphasis;
using Text = ui::Handle<std::string>;
using Flag = ui::Handle<bool>;

// What the note dialog is open for. The values are the dialog's own, never sent.
constexpr char const* kMaintenance = "maintenance";
constexpr char const* kCalibration = "calibration";
constexpr char const* kOutOfService = "outOfService";
constexpr char const* kReturn = "return";

// The chosen instrument, and the instrument the head, the panels and the dialogs work on.
struct Chosen {
    ui::AnyHandle id;
    ui::AnyHandle view;
    Flag any;
    Flag inService;
};

ui::Node calibrationBadge(ui::AnyHandle const& state) {
    return kit::statusBadge<CalibrationState>(state, {{"Current", "ok"}, {"DueSoon", "warn"}, {"Overdue", "err"}});
}

ui::Node serviceBadge(ui::AnyHandle const& state) {
    return kit::statusBadge<InstrumentState>(state, {{"InService", "ok"}, {"OutOfService", "err"}});
}

ui::Node instrumentTable(ui::AnyHandle const& rows, ui::Element const& table) {
    return ui::table(
               rows,
               {.key = ui::row(&InstrumentView::id),
                .columns = {{.name = "code",
                             .label = ui::t("lims.lab.instruments.code", "Code"),
                             .width = ui::stretch(),
                             .cell = lab::cell("code"),
                             .shrink = true},
                            {.name = "state",
                             .label = ui::t("lims.lab.instruments.state", "State"),
                             .width = ui::content(),
                             .cell = serviceBadge(ui::row("state"))},
                            {.name = "calibration",
                             .label = ui::t("lims.lab.instruments.calibration", "Calibration"),
                             .width = ui::content(),
                             .cell = calibrationBadge(ui::row("calibration"))}},
                .selectionMode = ui::Selection::Single,
                .empty = {ui::emptyState({.title = ui::t("lims.lab.instruments.none", "No instruments"),
                                          .text = ui::t("lims.lab.instruments.noneText",
                                                        "Instruments registered at your sites are listed here.")})}})
        .id(table)
        .a11y("Instruments")
        .testId("instruments");
}

ui::Node details(Chosen const& chosen) {
    auto const pair = [](ui::AnyHandle const& label, ui::AnyHandle const& value) {
        return ui::obj({{"label", label}, {"value", value}});
    };
    auto const& view = chosen.view;
    return ui::keyValue(
               {.items = ui::list(
                    {pair(ui::t("lims.lab.instruments.name", "Name"), view.at(&InstrumentView::name)),
                     pair(ui::t("lims.lab.instruments.serialNumber", "Serial number"),
                          view.at(&InstrumentView::serialNumber)),
                     pair(ui::t("lims.lab.instruments.location", "Location"), view.at(&InstrumentView::location)),
                     pair(ui::t("lims.lab.instruments.calibrationDue", "Calibration due"),
                          kit::day(view.at(&InstrumentView::calibrationDueAt))),
                     pair(ui::t("lims.lab.instruments.interval", "Calibrated every"),
                          ui::t("lims.lab.instruments.days", "{$count} days",
                                {{"count", view.at(&InstrumentView::calibrationIntervalDays)}}))}),
                .captionWidth = 17})
        .testId("details");
}

ui::Node eventTable(ui::AnyHandle const& rows) {
    return ui::table(rows,
                     {.key = ui::row(&InstrumentEventView::id),
                      .columns = {{.name = "recordedAt",
                                   .label = ui::t("lims.lab.instruments.when", "When"),
                                   .cell = ui::text({.text = lab::moment(ui::row("recordedAt"))})},
                                  {.name = "kind",
                                   .label = ui::t("lims.lab.instruments.event", "Event"),
                                   .cell = ui::text({.text = kit::statusWord<InstrumentEventKind>(ui::row("kind"))})},
                                  {.name = "note",
                                   .label = ui::t("lims.lab.instruments.note", "Note"),
                                   .width = ui::stretch(),
                                   .cell = lab::cell("note")},
                                  {.name = "recordedBy",
                                   .label = ui::t("lims.lab.instruments.by", "By"),
                                   .cell = lab::cell("recordedBy")}}})
        .a11y("Log")
        .testId("events");
}

ui::Node bookingTable(ui::AnyHandle const& rows) {
    return ui::table(rows, {.key = ui::row(&InstrumentBookingView::id),
                            .columns = {{.name = "startsAt",
                                         .label = ui::t("lims.lab.instruments.from", "From"),
                                         .cell = ui::text({.text = lab::moment(ui::row("startsAt"))})},
                                        {.name = "endsAt",
                                         .label = ui::t("lims.lab.instruments.to", "To"),
                                         .cell = ui::text({.text = lab::moment(ui::row("endsAt"))})},
                                        {.name = "purpose",
                                         .label = ui::t("lims.lab.instruments.purpose", "Purpose"),
                                         .width = ui::stretch(),
                                         .cell = lab::cell("purpose")},
                                        {.name = "bookedBy",
                                         .label = ui::t("lims.lab.instruments.by", "By"),
                                         .cell = lab::cell("bookedBy")}},
                            .empty = {ui::emptyState(
                                {.title = ui::t("lims.lab.instruments.noBookings", "Nobody has booked it")})}})
        .a11y("Bookings")
        .testId("bookings");
}

// The record's own actions, and the dialog they share: which action it is open for, and the note it sends.
struct NoteDialog {
    ui::Element dialog;
    Text doing;
    Text note;
    ui::MutationHandle<LogMaintenance> maintenance;
    ui::MutationHandle<RecordCalibration> calibration;
    ui::MutationHandle<TakeOutOfService> takeOut;
    ui::MutationHandle<ReturnToService> giveBack;

    [[nodiscard]] ui::Commands openFor(char const* action) const {
        return {ui::set(doing, std::string{action}), ui::set(note, std::string{}), ui::open(dialog)};
    }
};

NoteDialog declareNoteDialog(ui::Scope& screen, ui::ModelHandle<InstrumentModel> const& model, Chosen const& chosen) {
    auto const dialog = ui::element("noteDialog");
    auto const doing = screen.state("doing", std::string{kMaintenance});
    auto const note = screen.state("note", std::string{});
    // One action of the dialog: its body is the chosen instrument and the note, and its success closes the dialog.
    auto const declare = [&]<typename Action>(std::string const& name, std::string Action::* noteMember) {
        return screen.mutation<Action>(name, model,
                                       {.body = {{&Action::instrumentId, chosen.id}, {noteMember, note}},
                                        .concurrency = ui::Mode::Serial,
                                        .onSuccess = {ui::close(dialog)}});
    };
    return {.dialog = dialog,
            .doing = doing,
            .note = note,
            .maintenance = declare("maintenance", &LogMaintenance::note),
            .calibration = declare("calibration", &RecordCalibration::note),
            .takeOut = declare("takeOut", &TakeOutOfService::reason),
            .giveBack = declare("giveBack", &ReturnToService::note)};
}

ui::Node noteDialog(NoteDialog const& form) {
    auto const doing = [&form](char const* action) { return ui::eq(form.doing, action); };
    auto const title =
        ui::cond(doing(kCalibration), ui::t("lims.lab.instruments.recordCalibration", "Record calibration"),
                 ui::cond(doing(kOutOfService), ui::t("lims.lab.instruments.takeOut", "Take out of service"),
                          ui::cond(doing(kReturn), ui::t("lims.lab.instruments.giveBack", "Return to service"),
                                   ui::t("lims.lab.instruments.logMaintenance", "Log maintenance"))));
    ui::Commands const confirm = {
        ui::ifThen(doing(kCalibration), ui::run(form.calibration),
                   ui::ifThen(doing(kOutOfService), ui::run(form.takeOut),
                              ui::ifThen(doing(kReturn), ui::run(form.giveBack), ui::run(form.maintenance))))};
    return ui::dialog(form.dialog,
                      {lab::muted(ui::t("lims.lab.instruments.outOfServiceText",
                                        "It cannot be booked until someone returns it to service."))
                           .visible(doing(kOutOfService)),
                       lab::textField(form.note,
                                      ui::cond(doing(kOutOfService), ui::t("lims.lab.instruments.reason", "Reason"),
                                               ui::t("lims.lab.instruments.done", "What was done")),
                                      "note")},
                      {.title = title,
                       .cancel = ui::close(ui::self),
                       .actions = {{.id = "cancelNote",
                                    .label = ui::t("lims.lab.instruments.cancel", "Cancel"),
                                    .onClick = ui::close(ui::self)},
                                   {.id = "confirmNote",
                                    .label = title,
                                    .emphasis = ButtonEmphasis::Primary,
                                    .enabled = !ui::isEmpty(form.note),
                                    .onClick = confirm}}})
        .testId("noteDialog");
}

ui::Node recordActions(Chosen const& chosen, NoteDialog const& form, ui::Commands const& book) {
    auto const button = [](ui::AnyHandle const& label, std::string const& testId, ui::Commands const& onClick) {
        return ui::button({.label = label, .onClick = onClick}).testId(testId);
    };
    return ui::row(
        {button(ui::t("lims.lab.instruments.book", "Book…"), "book", book).enabled(chosen.inService),
         button(ui::t("lims.lab.instruments.logMaintenanceOpen", "Log maintenance…"), "maintenance",
                form.openFor(kMaintenance)),
         button(ui::t("lims.lab.instruments.recordCalibrationOpen", "Record calibration…"), "calibrationButton",
                form.openFor(kCalibration)),
         button(ui::t("lims.lab.instruments.takeOutOpen", "Take out of service…"), "takeOut",
                form.openFor(kOutOfService))
             .visible(chosen.inService),
         button(ui::t("lims.lab.instruments.giveBackOpen", "Return to service…"), "giveBack", form.openFor(kReturn))
             .visible(!chosen.inService)},
        {.gap = 1, .wrap = true});
}

// Booking: what for, from when and until when. The model decides whether the time is free.
struct Booking {
    ui::Commands openCommands;
    ui::Node dialog;
};

Booking declareBooking(ui::Scope& screen, ui::ModelHandle<InstrumentModel> const& model, Chosen const& chosen) {
    auto const element = ui::element("bookDialog");
    auto const purpose = screen.state("purpose", std::string{});
    auto const startsAt = screen.state<ui::Any>("startsAt");
    auto const endsAt = screen.state<ui::Any>("endsAt");
    auto const book = screen.mutation<BookInstrument>("book", model,
                                                      {.body = {{&BookInstrument::instrumentId, chosen.id},
                                                                {&BookInstrument::purpose, purpose},
                                                                {&BookInstrument::startsAt, startsAt},
                                                                {&BookInstrument::endsAt, endsAt}},
                                                       .concurrency = ui::Mode::Serial,
                                                       .onSuccess = {ui::close(element)}});
    auto const ready = !ui::isEmpty(purpose) && ui::engaged(startsAt) && ui::engaged(endsAt);
    auto const dialog =
        ui::dialog(element,
                   {lab::failureBanner({lab::failureOf(book)}).testId("bookFailure"),
                    lab::textField(purpose, ui::t("lims.lab.instruments.purpose", "Purpose"), "purpose"),
                    lab::dateField(startsAt, ui::t("lims.lab.instruments.from", "From"), "startsAt", "dateTime"),
                    lab::dateField(endsAt, ui::t("lims.lab.instruments.to", "To"), "endsAt", "dateTime")},
                   {.title = ui::t("lims.lab.instruments.bookTitle", "Book the instrument"),
                    .cancel = ui::close(ui::self),
                    .actions = {{.id = "cancelBook",
                                 .label = ui::t("lims.lab.instruments.cancel", "Cancel"),
                                 .onClick = ui::close(ui::self)},
                                {.id = "confirmBook",
                                 .label = ui::t("lims.lab.instruments.confirmBook", "Book"),
                                 .emphasis = ButtonEmphasis::Primary,
                                 .enabled = ready,
                                 .onClick = ui::run(book)}}})
            .testId("bookDialog");
    return {.openCommands = {ui::set(purpose, std::string{}), ui::set(startsAt, ui::AnyHandle{nullptr}),
                             ui::set(endsAt, ui::AnyHandle{nullptr}), ui::open(element)},
            .dialog = dialog};
}

// Registering an instrument, a head action's dialog. The site is one the caller can see; the model decides whether
// they supervise it.
ui::Node declareRegistration(ui::Scope& screen, ui::ModelHandle<InstrumentModel> const& model) {
    auto const element = ui::element("registerDialog");
    auto const org = screen.model<OrgModel>("org");
    auto const sites = screen.query<ListSites>("sites", org);
    auto const site = screen.state<ui::Any>("site");
    auto const code = screen.state("code", std::string{});
    auto const name = screen.state("name", std::string{});
    auto const location = screen.state("location", std::string{});
    auto const serialNumber = screen.state("serialNumber", std::string{});
    auto const dueAt = screen.state<ui::Any>("dueAt");
    auto const interval = screen.state("interval", std::int64_t{365});
    auto const registration = screen.mutation<RegisterInstrument>(
        "register", model,
        {.body = {{&RegisterInstrument::siteId, site},
                  {&RegisterInstrument::code, code},
                  {&RegisterInstrument::name, name},
                  {&RegisterInstrument::location, location},
                  {&RegisterInstrument::serialNumber, serialNumber},
                  {&RegisterInstrument::calibrationDueAt, dueAt},
                  {&RegisterInstrument::calibrationIntervalDays, interval}},
         .concurrency = ui::Mode::Serial,
         .onSuccess = {ui::close(element), ui::set(code, std::string{}), ui::set(name, std::string{}),
                       ui::set(serialNumber, std::string{})}});
    screen.action({.id = "register",
                   .label = ui::t("lims.lab.instruments.register", "Register instrument"),
                   .emphasis = ButtonEmphasis::Primary,
                   .onClick = ui::open(element)});
    auto const ready = ui::engaged(site) && !ui::isEmpty(code) && !ui::isEmpty(name) && !ui::isEmpty(location) &&
                       ui::engaged(dueAt) && interval > 0;
    auto const every = [](std::int64_t days, ui::AnyHandle const& label) {
        return ui::obj({{"key", days}, {"label", label}});
    };
    return ui::dialog(element,
                      {lab::failureBanner({lab::failureOf(registration)}).testId("registerFailure"),
                       lab::choiceField(sites.value().at(&ListSitesResult::sites), site,
                                        ui::t("lims.lab.instruments.site", "Site"), "site"),
                       lab::textField(code, ui::t("lims.lab.instruments.code", "Code"), "code"),
                       lab::textField(name, ui::t("lims.lab.instruments.name", "Name"), "name"),
                       lab::textField(location, ui::t("lims.lab.instruments.location", "Location"), "location"),
                       lab::textField(serialNumber, ui::t("lims.lab.instruments.serialNumber", "Serial number"),
                                      "serialNumber")
                           .required(false),
                       lab::dateField(dueAt, ui::t("lims.lab.instruments.calibrationDue", "Calibration due"), "dueAt",
                                      "date"),
                       ui::select({.options = ui::list(
                                       {every(90, ui::t("lims.lab.instruments.quarterly", "Every quarter")),
                                        every(182, ui::t("lims.lab.instruments.halfYearly", "Every half year")),
                                        every(365, ui::t("lims.lab.instruments.yearly", "Every year"))}),
                                   .selected = interval,
                                   .label = ui::t("lims.lab.instruments.calibrated", "Calibrated"),
                                   .onChoose = ui::set(interval, ui::event())})
                           .with("showLabel", ui::AnyHandle{true})
                           .testId("interval")},
                      {.title = ui::t("lims.lab.instruments.register", "Register instrument"),
                       .cancel = ui::close(ui::self),
                       .actions = {{.id = "cancelRegister",
                                    .label = ui::t("lims.lab.instruments.cancel", "Cancel"),
                                    .onClick = ui::close(ui::self)},
                                   {.id = "confirmRegister",
                                    .label = ui::t("lims.lab.instruments.confirmRegister", "Register"),
                                    .emphasis = ButtonEmphasis::Primary,
                                    .enabled = ready,
                                    .onClick = ui::run(registration)}}})
        .testId("registerDialog");
}

}  // namespace

ui::Screen labInstrumentsScreen() {
    return ui::screen(std::string{kLabInstruments}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.instruments.title", "Instruments"));
        // An opener names the instrument to show; a row chosen here takes its place.
        auto const named = screen.param<std::optional<std::int64_t>>("instrumentId");
        auto const model = screen.model<InstrumentModel>("instrument");
        auto const list = screen.query<ListInstruments>("instruments", model);
        auto const rows = list.value().at(&ListInstrumentsResult::instruments);
        auto const table = ui::element("instrumentTable");
        Chosen chosen;
        chosen.id = screen.let("chosen", ui::coalesce({ui::call("first", {table.selection()}), named}));
        chosen.view = screen.let("view", lab::rowOf(rows, chosen.id));
        chosen.any = ui::engaged(chosen.view);
        chosen.inService = ui::eq(chosen.view.at(&InstrumentView::state), "InService");
        auto const events = screen.query<ListInstrumentEvents>(
            "events", model, {{&ListInstrumentEvents::instrumentId, chosen.id}}, {.when = chosen.any});
        auto const bookings = screen.query<ListInstrumentBookings>(
            "bookings", model, {{&ListInstrumentBookings::instrumentId, chosen.id}}, {.when = chosen.any});

        auto const form = declareNoteDialog(screen, model, chosen);
        auto const booking = declareBooking(screen, model, chosen);
        auto const registerDialog = declareRegistration(screen, model);

        auto const listPanel = ui::panel({instrumentTable(rows, table)},
                                         {.title = ui::t("lims.lab.instruments.title", "Instruments"), .padding = 2});
        auto const& view = chosen.view;
        auto const head = ui::row(
            {ui::text({.text = view.at(&InstrumentView::code), .role = std::string{"section"}}).testId("chosenCode"),
             serviceBadge(view.at(&InstrumentView::state)).testId("chosenState"),
             calibrationBadge(view.at(&InstrumentView::calibration)).testId("chosenCalibration"),
             lab::muted(view.at(&InstrumentView::stateReason)).visible(!chosen.inService).testId("stateReason")},
            {.gap = 1, .align = morph::ui::Align::Center});
        auto const record =
            ui::column(
                {ui::panel({ui::column({head, recordActions(chosen, form, booking.openCommands), details(chosen)},
                                       {.gap = 2})},
                           {.padding = 2}),
                 ui::panel({bookingTable(bookings.value().at(&ListInstrumentBookingsResult::bookings))},
                           {.title = ui::t("lims.lab.instruments.bookings", "Bookings"), .padding = 2}),
                 ui::panel({eventTable(events.value().at(&ListInstrumentEventsResult::events))},
                           {.title = ui::t("lims.lab.instruments.log", "Log"), .padding = 2})},
                {.gap = 2})
                .visible(chosen.any)
                .testId("record");
        return ui::column(
            {lab::failureBanner({list.error(), events.error(), bookings.error(), lab::failureOf(form.maintenance),
                                 lab::failureOf(form.calibration), lab::failureOf(form.takeOut),
                                 lab::failureOf(form.giveBack)}),
             lab::listAndDetail(screen, listPanel, record), noteDialog(form), booking.dialog, registerDialog},
            {.gap = 2});
    });
}

}  // namespace lims::screens
