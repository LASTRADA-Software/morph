// SPDX-License-Identifier: Apache-2.0
//
// The lab operations console: LabTrack's overview for QC chemistry, site A, at 09:41 on the morning HPLC-02
// failed system suitability. The dashboard: the suitability alert, the day's figures, the assay control chart, the
// instruments, and the worklist beside a non-modal sample pane that steps through it. The held sample cannot be
// submitted, and the pane says why. The design's sidebar is the shell's navigator, whose counts the app document
// gives.

#include <array>
#include <cstddef>
#include <cstdint>
#include <morph/util/rational.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lab_screens.hpp"
#include "lims_screens.hpp"
#include "screen_layout.hpp"
#include "stub_screens.hpp"

namespace lims::screens::stub {

namespace {

namespace ui = layout::ui;
using layout::Align;
using layout::ButtonEmphasis;
using morph::ui::ControlShape;
using Text = ui::Handle<std::string>;
using Flag = ui::Handle<bool>;
using Count = ui::Handle<std::int64_t>;

constexpr char const* kHoldReason =
    "Can't submit: HPLC-02 is on suitability hold. Rerun, or record an assessment of the failure.";

// ── The data ─────────────────────────────────────────────────────────────────────────────────────────────────────

struct Kpi {
    char const* key;
    char const* label;
    char const* value;
    char const* note;
    char const* compactNote;
    bool alarming;
};

constexpr std::array<Kpi, 4> kKpis{{
    {.key = "received",
     .label = "Received today",
     .value = "64",
     .note = "58 on a typical Thursday",
     .compactNote = "",
     .alarming = false},
    {.key = "progress",
     .label = "In progress",
     .value = "38",
     .note = "18 of them on hold",
     .compactNote = "18 on hold",
     .alarming = false},
    {.key = "due",
     .label = "Past due",
     .value = "7",
     .note = "2 of them STAT",
     .compactNote = "2 STAT",
     .alarming = true},
    {.key = "review",
     .label = "Awaiting review",
     .value = "4",
     .note = "oldest 2 h 10 min",
     .compactNote = "",
     .alarming = false},
}};

struct Instrument {
    char const* name;
    char const* status;
    char const* tone;
};

constexpr std::array<Instrument, 5> kInstruments{{
    {.name = "HPLC-02", .status = "Suitability hold", .tone = "err"},
    {.name = "HPLC-01", .status = "Running · 14 queued", .tone = "ok"},
    {.name = "Dissolution bath 1", .status = "Run 2 of 3", .tone = "info"},
    {.name = "Karl Fischer", .status = "Calibration due today", .tone = "warn"},
    {.name = "UV-Vis 01", .status = "Idle", .tone = "neutral"},
}};

// The assay control's last 20 runs on HPLC-02, in tenths of a standard deviation from the mean (100.0 %, SD 0.4).
constexpr std::array<std::int64_t, 20> kControlRuns{-3, 3, -6, 1,  7, -2, -8, 2, 4,  -4,
                                                    -1, 8, -3, -9, 3, 4,  -3, 9, 14, 34};

struct Sample {
    char const* id;
    char const* test;
    char const* product;
    char const* lot;
    char const* instrument;
    char const* priority;
    char const* due;
    bool overdue;
    char const* status;
    char const* statusTone;
    bool held;
};

constexpr std::array<Sample, 6> kSamples{{
    {.id = "S-26-104170",
     .test = "Assay, impurities",
     .product = "Paracetamol 500 mg",
     .lot = "L-26-0377",
     .instrument = "HPLC-02",
     .priority = "STAT",
     .due = "22 min overdue",
     .overdue = true,
     .status = "Result entry",
     .statusTone = "info",
     .held = true},
    {.id = "S-26-104198",
     .test = "Water (KF)",
     .product = "Lactose monohydrate",
     .lot = "L-26-0390",
     .instrument = "Karl Fischer",
     .priority = "Urgent",
     .due = "10:30",
     .overdue = false,
     .status = "Queued",
     .statusTone = "neutral",
     .held = false},
    {.id = "S-26-104176",
     .test = "Dissolution",
     .product = "Ibuprofen 400 mg",
     .lot = "L-26-0381",
     .instrument = "Dissolution bath 1",
     .priority = "Routine",
     .due = "16:00",
     .overdue = false,
     .status = "Measured",
     .statusTone = "info",
     .held = false},
    {.id = "S-26-104221",
     .test = "TOC, conductivity",
     .product = "Purified water, loop 3",
     .lot = "—",
     .instrument = "TOC analyser",
     .priority = "Routine",
     .due = "14:00",
     .overdue = false,
     .status = "Queued",
     .statusTone = "neutral",
     .held = false},
    {.id = "S-26-104159",
     .test = "Assay",
     .product = "Paracetamol 500 mg",
     .lot = "L-26-0362",
     .instrument = "HPLC-02",
     .priority = "Routine",
     .due = "25-Oct 09:00",
     .overdue = false,
     .status = "On hold",
     .statusTone = "warn",
     .held = true},
    {.id = "S-26-104150",
     .test = "Identity (IR)",
     .product = "Paracetamol 500 mg",
     .lot = "L-26-0381",
     .instrument = "FTIR-01",
     .priority = "Routine",
     .due = "25-Oct 12:00",
     .overdue = false,
     .status = "Registered",
     .statusTone = "neutral",
     .held = false},
}};

struct Analyte {
    char const* sample;
    char const* key;
    char const* name;
    char const* value;
    char const* unit;
    std::int64_t places;
    // Limits scaled by the places; negative where the specification sets none.
    std::int64_t low;
    std::int64_t high;
    char const* spec;
    // Counted in the sample's total impurities.
    bool impurity;
    bool total;
};

constexpr std::array<Analyte, 6> kAnalytes{{
    {.sample = "S-26-104170",
     .key = "assay",
     .name = "Assay",
     .value = "98.9",
     .unit = "% LC",
     .places = 1,
     .low = 950,
     .high = 1050,
     .spec = "95.0–105.0",
     .impurity = false,
     .total = false},
    {.sample = "S-26-104170",
     .key = "impA",
     .name = "Impurity A",
     .value = "0.03",
     .unit = "%",
     .places = 2,
     .low = -1,
     .high = 10,
     .spec = "≤ 0.10",
     .impurity = true,
     .total = false},
    {.sample = "S-26-104170",
     .key = "impB",
     .name = "Impurity B",
     .value = "0.21",
     .unit = "%",
     .places = 2,
     .low = -1,
     .high = 20,
     .spec = "≤ 0.20",
     .impurity = true,
     .total = false},
    {.sample = "S-26-104170",
     .key = "total",
     .name = "Total impurities",
     .value = "",
     .unit = "%",
     .places = 2,
     .low = -1,
     .high = 50,
     .spec = "≤ 0.50",
     .impurity = false,
     .total = true},
    {.sample = "S-26-104198",
     .key = "water",
     .name = "Water",
     .value = "",
     .unit = "%",
     .places = 1,
     .low = -1,
     .high = 5,
     .spec = "≤ 0.5",
     .impurity = false,
     .total = false},
    {.sample = "S-26-104176",
     .key = "q30",
     .name = "Dissolved at 30 min",
     .value = "92",
     .unit = "%",
     .places = 0,
     .low = 80,
     .high = -1,
     .spec = "Q = 80",
     .impurity = false,
     .total = false},
}};

struct Custody {
    char const* sample;
    char const* step;
    char const* detail;
    bool alarm;
};

constexpr std::array<Custody, 7> kCustody{{
    {.sample = "S-26-104170", .step = "Sampled", .detail = "QA, packaging line 2 · 24-Oct 06:50", .alarm = false},
    {.sample = "S-26-104170", .step = "Received", .detail = "J. Ruiz · 07:05", .alarm = false},
    {.sample = "S-26-104170", .step = "Prepared", .detail = "2 preparations · M. Kaur · 08:10", .alarm = false},
    {.sample = "S-26-104170", .step = "Held", .detail = "suitability failure on HPLC-02 · 09:40", .alarm = true},
    {.sample = "S-26-104198", .step = "Received", .detail = "J. Ruiz · 07:40", .alarm = false},
    {.sample = "S-26-104176", .step = "Received", .detail = "J. Ruiz · 06:58", .alarm = false},
    {.sample = "S-26-104159", .step = "Held", .detail = "suitability failure on HPLC-02 · 09:40", .alarm = true},
}};

std::int64_t scaleOf(std::int64_t places) {
    std::int64_t scale = 1;
    for (std::int64_t place = 0; place < places; ++place) {
        scale *= 10;
    }
    return scale;
}

ui::AnyHandle limit(std::int64_t scaled, std::int64_t places) {
    if (scaled < 0) {
        return ui::AnyHandle{nullptr};
    }
    return ui::AnyHandle{morph::math::Rational{morph::math::Numerator{scaled},
                                               morph::math::Denominator{scaleOf(places)},
                                               morph::math::DecimalPlaces{static_cast<std::uint8_t>(places)}}};
}

char const* priorityTone(std::string_view priority) {
    if (priority == "STAT") {
        return "err";
    }
    return priority == "Urgent" ? "warn" : "neutral";
}

ui::AnyHandle sampleList() {
    std::vector<ui::AnyHandle> items;
    items.reserve(kSamples.size());
    std::int64_t index = 0;
    for (Sample const& sample : kSamples) {
        items.push_back(ui::obj({{"index", index++},
                                 {"id", sample.id},
                                 {"test", sample.test},
                                 {"product", sample.product},
                                 {"lot", sample.lot},
                                 {"instrument", sample.instrument},
                                 {"priority", sample.priority},
                                 {"priorityTone", priorityTone(sample.priority)},
                                 {"due", sample.due},
                                 {"overdue", sample.overdue},
                                 {"status", sample.status},
                                 {"statusTone", sample.statusTone},
                                 {"held", sample.held}}));
    }
    return ui::list(items);
}

ui::AnyHandle analyteList() {
    std::vector<ui::AnyHandle> items;
    items.reserve(kAnalytes.size());
    for (Analyte const& analyte : kAnalytes) {
        items.push_back(ui::obj({{"sample", analyte.sample},
                                 {"key", analyte.key},
                                 {"name", analyte.name},
                                 {"value", analyte.value},
                                 {"unit", analyte.unit},
                                 {"places", analyte.places},
                                 {"low", limit(analyte.low, analyte.places)},
                                 {"high", limit(analyte.high, analyte.places)},
                                 {"spec", analyte.spec},
                                 {"impurity", analyte.impurity},
                                 {"total", analyte.total}}));
    }
    return ui::list(items);
}

ui::AnyHandle custodyList() {
    std::vector<ui::AnyHandle> items;
    items.reserve(kCustody.size());
    std::int64_t index = 0;
    for (Custody const& entry : kCustody) {
        items.push_back(ui::obj({{"key", index++},
                                 {"sample", entry.sample},
                                 {"step", entry.step},
                                 {"detail", entry.detail},
                                 {"alarm", entry.alarm}}));
    }
    return ui::list(items);
}

struct Console {
    ui::Element rerunDialog = ui::element("rerunDialog");
    ui::AnyHandle width;
    ui::AnyHandle samples;
    ui::AnyHandle analytes;
    ui::AnyHandle custody;
    Count current;
    Text search;
    Text lab;
    Text rerunReason;
    Flag rerunOpen;
    ui::AnyHandle selected;
    Flag held;
    ui::AnyHandle total;
};

// A field of the sample the pane shows.
ui::AnyHandle field(Console const& console, char const* name) {
    auto const shown = ui::filter(console.samples, "sample", [&console](ui::AnyHandle const& sample) {
        return ui::eq(sample.at("index"), console.current);
    });
    return ui::call("first", {shown}).at(name);
}

Console declare(ui::Scope& screen) {
    Console console;
    console.width = layout::widthClass(screen);
    console.samples = screen.state<ui::Any>("samples", sampleList());
    console.analytes = screen.state<ui::Any>("analytes", analyteList());
    console.custody = screen.let("custody", custodyList());
    console.current = screen.state("current", std::int64_t{0});
    console.search = screen.state("search", std::string{});
    console.lab = screen.state("lab", std::string{"qc-chem-a"});
    console.rerunReason = screen.state("rerunReason", std::string{});
    console.rerunOpen = screen.state("rerunOpen", false);
    console.selected = screen.let("selectedSample", field(console, "id"));
    console.held = screen.let("held", Flag{ui::coalesce({field(console, "held"), ui::AnyHandle{false}})});
    auto const impurities =
        ui::filter(console.analytes, "analyte", [&console](ui::AnyHandle const& analyte) -> ui::AnyHandle {
            return ui::eq(analyte.at("sample"), console.selected) && Flag{analyte.at("impurity")};
        });
    console.total = screen.let(
        "totalImpurities", ui::call("sum", {ui::map(impurities, "analyte", [](ui::AnyHandle const& analyte) {
                                        return ui::call("parseDecimal", {analyte.at("value"), analyte.at("places")});
                                    })}));
    return console;
}

// ── The head ─────────────────────────────────────────────────────────────────────────────────────────────────────

ui::Command open(std::string_view screen) { return ui::navigate(std::string{screen}); }

ui::Commands findSample(Console const& console) {
    auto const matching = ui::filter(console.samples, "sample", [](ui::AnyHandle const& sample) {
        return ui::eq(sample.at("id"), ui::call("trim", {ui::event()}));
    });
    auto const index = ui::call("first", {matching}).at("index");
    return ui::ifThen(ui::engaged(index), {ui::set(console.current, index), ui::set(console.search, std::string{})},
                      ui::notify(ui::format("No sample {0} on today's worklist.", {ui::event()}), ui::Role::Warning));
}

// The lab and the sample search are head tools on the expanded layout, the one that draws them, and the connection
// is a head badge; the user is the shell's principal.
void declareHead(ui::Scope& screen, Console const& console) {
    // The connection and the tools close the title's line; the compact head is dark, as the design draws it.
    screen.leadPlacement("end");
    screen.headSurface(ui::cond(ui::eq(console.width, "compact"), ui::AnyHandle{"darkHead"}, ui::AnyHandle{nullptr}));
    screen.status({.text = "Connected", .tone = "ok", .visible = !Flag{ui::eq(console.width, "compact")}});
    // Compact has no room for the head's tools, so scanning a sample is its one head action, an icon alone.
    screen.action({.id = "scan",
                   .label = "Scan",
                   .icon = "scan",
                   .iconOnly = true,
                   .emphasis = ButtonEmphasis::Ghost,
                   .visible = ui::eq(console.width, "compact"),
                   .onClick = open(kLabReceipt)});
    auto const labs = ui::list({ui::obj({{"key", "qc-chem-a"}, {"label", "QC chemistry, site A"}}),
                                ui::obj({{"key", "qc-micro-a"}, {"label", "QC microbiology, site A"}})});
    Flag const expanded = !Flag{ui::eq(console.width, "compact")};
    screen.tool(ui::HeadSelectOptions{.id = "lab",
                                      .label = "Lab",
                                      .options = labs,
                                      .selected = console.lab,
                                      .onChoose = {ui::set(console.lab, ui::event())},
                                      .width = 22,
                                      .visible = expanded});
    screen.tool(ui::HeadSearchOptions{.id = "find",
                                      .label = "Find a sample",
                                      .value = console.search,
                                      .placeholder = "Scan or type a sample ID",
                                      .onChange = {ui::set(console.search, ui::event())},
                                      .onSubmit = findSample(console),
                                      .width = 28,
                                      .visible = expanded});
}

// ── The dashboard ────────────────────────────────────────────────────────────────────────────────────────────────

ui::Node alert(bool compact) {
    return ui::banner(
               {.tone = "err",
                .text = compact ? "System suitability failed on HPLC-02 at 09:40: tailing 2.3, limit 2.0. 18 "
                                  "results on hold."
                                : "System suitability failed on HPLC-02 at 09:40 CEST: tailing 2.3, limit 2.0. "
                                  "18 results from this run are on hold.",
                // The lead phrase is the strong run; the rest is plain.
                .spans = ui::spans({ui::strong("System suitability failed on HPLC-02"),
                                    compact ? " at 09:40: tailing 2.3, limit 2.0. 18 results on hold."
                                            : " at 09:40 CEST: tailing 2.3, limit 2.0. 18 results from this run "
                                              "are on hold."}),
                .action = ui::ActionPart{.label = "Open run", .onClick = open("lims.stub.instrument")},
                .actionStyle = morph::ui::BannerActionStyle::Button,
                .actionStretch = compact})
        .a11y("System suitability failed on HPLC-02", "alert")
        .testId("alert");
}

ui::Node kpis(bool compact) {
    std::vector<ui::Node> tiles;
    for (Kpi const& kpi : kKpis) {
        char const* const note = compact ? kpi.compactNote : kpi.note;
        // The figure is a display text, in the error tone while it alarms.
        ui::TextOptions figure{.text = kpi.value, .role = "display"};
        if (kpi.alarming) {
            figure.tone = "err";
        }
        std::vector<ui::Node> lines{layout::muted(kpi.label), ui::text(figure).testId(std::string{"kpi-"} + kpi.key)};
        if (std::string_view{note}.empty()) {
            lines.push_back(ui::spacer());
        } else {
            lines.push_back(ui::text({.text = note, .role = "caption"}));
        }
        tiles.push_back(ui::panel({ui::column(lines, {.gap = 0})}, {.padding = 2}).a11y(kpi.label));
    }
    // The tiles stretch to the row's tallest, so a tile with no note is as tall as one with. Tracks size the columns
    // equally and place the cells to fill their rows.
    std::vector<ui::GridTrack> const tracks(compact ? 2U : 4U);
    return ui::grid(tiles, {.gap = 1, .tracks = tracks, .align = Align::Stretch}).testId("kpis");
}

// The assay control's runs as % LC values, 100.00 + 0.04 per tenth of an SD, each with the rule it broke.
ui::AnyHandle controlRuns() {
    std::vector<ui::AnyHandle> runs;
    for (std::size_t index = 0; index < kControlRuns.size(); ++index) {
        bool const latest = index + 1 == kControlRuns.size();
        runs.push_back(ui::obj({{"run", static_cast<std::int64_t>(index + 1)},
                                {"value", limit(10000 + (4 * kControlRuns.at(index)), 2)},
                                {"tone", latest ? ui::AnyHandle{"err"} : ui::AnyHandle{nullptr}},
                                {"violation", latest ? ui::AnyHandle{"+3.4SD, rule 1-3s"} : ui::AnyHandle{nullptr}}}));
    }
    return ui::list(runs);
}

// A control line @p sds standard deviations from the mean, 100.0 % with an SD of 0.4.
ui::ReferenceLine controlLine(std::int64_t sds, char const* label, char const* tone, ui::LineStyle style) {
    return {.value = limit(1000 + (4 * sds), 1),
            .label = label,
            .tone = *tone == '\0' ? ui::AnyHandle{} : ui::AnyHandle{tone},
            .style = style};
}

// The Levey-Jennings chart: the 20 runs against the mean and the ±1, 2 and 3 SD lines, the run that broke a rule
// marked with the rule. Twelve units tall, so each of the seven lines has a row of its own on the terminal.
ui::Node controlChart() {
    using ui::LineStyle;
    return ui::column(
        {ui::row({layout::section("Assay control, HPLC-02 · last 20 runs").sizing(ui::stretch()),
                  ui::text({.text = "mean 100.0 % · SD 0.4", .role = "caption"})},
                 {.gap = 1, .align = Align::Center}),
         ui::chart(
             {.summary = "Levey-Jennings chart: 19 runs within 2 SD, the latest run at plus 3.4 SD, beyond the 3 SD "
                         "limit",
              .series = {{.points = controlRuns(),
                          .y = [](ui::AnyHandle const& run) { return run.at("value"); },
                          .xLabel = [](ui::AnyHandle const& run) { return run.at("run"); },
                          .tone = [](ui::AnyHandle const& run) { return run.at("tone"); },
                          .note = [](ui::AnyHandle const& run) { return run.at("violation"); }}},
              .lines = {controlLine(3, "+3SD", "err", LineStyle::Dashed),
                        controlLine(2, "+2SD", "warn", LineStyle::Dashed),
                        controlLine(1, "+1SD", "", LineStyle::Dotted), controlLine(0, "mean", "", LineStyle::Solid),
                        controlLine(-1, "−1SD", "", LineStyle::Dotted),
                        controlLine(-2, "−2SD", "warn", LineStyle::Dashed),
                        controlLine(-3, "−3SD", "err", LineStyle::Dashed)},
              .yPlaces = 1,
              .yLabel = "% LC"})
             .sizing(ui::stretch(), ui::fixed(12))
             .testId("chart"),
         ui::text({.text = "Run 20: 101.4 % LC, +3.4 SD, rule 1-3s", .role = "error"}).testId("chart-violation")},
        {.gap = 1});
}

ui::Node instruments() {
    std::vector<ui::Node> rows{layout::section("Instruments")};
    for (Instrument const& instrument : kInstruments) {
        rows.push_back(ui::row({ui::text({.text = instrument.name}).sizing(ui::stretch()),
                                layout::tag(instrument.status, instrument.tone)},
                               {.gap = 1, .align = Align::Center})
                           .testId(std::string{"instrument-"} + instrument.name));
    }
    return ui::column(rows, {.gap = 2}).testId("instruments");
}

// ── The worklist and the sample pane ─────────────────────────────────────────────────────────────────────────────

ui::Node dueCell(bool prefixed = false) {
    // A card names what the time is, "due 10:30"; an overdue one already says so, "22 min overdue".
    ui::AnyHandle const text = prefixed ? ui::cond(Flag{ui::row("overdue")}, ui::AnyHandle{ui::row("due")},
                                                   ui::AnyHandle{ui::format("due {0}", {ui::row("due")})})
                                        : ui::AnyHandle{ui::row("due")};
    return ui::text({.text = text, .role = ui::cond(Flag{ui::row("overdue")}, Text{"error"}, Text{"normal"})});
}

ui::Node worklistTable(Console const& console, ui::AnyHandle const& rows, std::string const& testId) {
    std::vector<ui::TableColumn> const columns{
        {.name = "id", .label = "Sample", .width = ui::fixed(11), .role = "mono"},
        {.name = "test", .label = "Test", .width = ui::content(), .wrap = false},
        {.name = "priority",
         .label = "Priority",
         .width = ui::content(),
         .cell = layout::priorityTag(ui::row("priority"))},
        {.name = "due", .label = "Due", .width = ui::fixed(12), .cell = dueCell(), .wrap = false},
        {.name = "status",
         .label = "Status",
         .width = ui::stretch(),
         .cell = layout::tag(ui::row("status"), ui::row("statusTone")),
         .shrink = true}};
    // The sample in the pane is the table's selection: the id of the row at `current`, and a click on a row makes it
    // current.
    auto const atCurrent = ui::filter(rows, "entry", [&console](ui::AnyHandle const& entry) -> ui::AnyHandle {
        return ui::eq(entry.at("index"), console.current);
    });
    auto const picked = ui::filter(rows, "entry", [](ui::AnyHandle const& entry) -> ui::AnyHandle {
        return ui::includes(ui::event(), entry.at("id"));
    });
    return ui::table(
               rows,
               {.key = ui::row("id"),
                .columns = layout::unfiltered(columns),
                .selectionMode = ui::Selection::Single,
                .selection = ui::map(atCurrent, "entry", [](ui::AnyHandle const& entry) { return entry.at("id"); }),
                .onSelectionChange = ui::set(
                    console.current,
                    ui::call("first", {ui::map(picked, "entry",
                                               [](ui::AnyHandle const& entry) { return entry.at("index"); })})),
                .onActivate = ui::set(console.current, ui::row("index"))})
        .bleed()
        .a11y("Worklist")
        .testId(testId);
}

ui::AnyHandle heldSamples(Console const& console) {
    return ui::filter(console.samples, "sample", [](ui::AnyHandle const& sample) { return sample.at("held"); });
}

ui::Node reviewList() {
    return ui::column({layout::muted("WS-2026-0412 · Assay and impurities · M. Kaur · 2 h 10 min"),
                       layout::muted("WS-2026-0409 · Water (KF) · A. Meyer · 1 h 05 min"),
                       layout::muted("WS-2026-0405 · Dissolution · J. Ruiz · 48 min"),
                       layout::muted("WS-2026-0398 · Identity (IR) · M. Kaur · 20 min")},
                      {.gap = 1})
        .testId("review-list");
}

ui::Node worklistTabs(Console const& console) {
    return ui::tabs({{.label = "Worklist 38", .children = {worklistTable(console, console.samples, "worklist")}},
                     {.label = "On hold 18",
                      .children = {worklistTable(console, heldSamples(console), "on-hold"),
                                   layout::muted("The 2 on hold from today's worklist, of 18.")}},
                     {.label = "Review 4", .children = {reviewList()}}},
                    // The strip and each page are padded, and the table bleeds past the padding to the pane's edges.
                    {.inset = 2})
        .testId("worklist-tabs");
}

// Evaluates an analyte, the total from the sample's impurities, against its limits.
struct Evaluation {
    ui::AnyHandle shown;
    Text label;
    Text tone;
    // Whether the value is outside its limits, which the input outlines in the error tone.
    Flag outOfSpec;
};

Evaluation evaluate(Console const& console) {
    Flag const total = Flag{ui::row("total")};
    auto const shown =
        ui::cond(total, ui::AnyHandle{ui::call("decimal", {console.total, std::int64_t{2}})}, ui::row("value"));
    auto const number =
        ui::cond(total, console.total, ui::call("parseDecimal", {ui::row("value"), ui::row("places")}));
    Flag const above = ui::engaged(ui::row("high")) && number > ui::row("high");
    Flag const below = ui::engaged(ui::row("low")) && number < ui::row("low");
    Flag const empty = !ui::engaged(number);
    return Evaluation{
        .shown = shown,
        .label = ui::cond(empty, Text{"To enter"}, ui::cond(above || below, Text{"Out of spec"}, Text{"Within"})),
        .tone = ui::cond(empty, Text{"neutral"}, ui::cond(above || below, Text{"err"}, Text{"ok"})),
        .outOfSpec = above || below};
}

ui::Commands enterResult(Console const& console) {
    auto const updated = ui::map(console.analytes, "analyte", [](ui::AnyHandle const& analyte) -> ui::AnyHandle {
        Flag const here = ui::eq(analyte.at("sample"), ui::row("sample")) && ui::eq(analyte.at("key"), ui::row("key"));
        std::vector<std::pair<std::string, ui::AnyHandle>> fields;
        for (char const* const name :
             {"sample", "key", "name", "unit", "places", "low", "high", "spec", "impurity", "total"}) {
            fields.emplace_back(name, analyte.at(name));
        }
        fields.emplace_back("value", ui::event());
        return ui::cond(here, ui::obj(fields), analyte);
    });
    return ui::set(console.analytes, updated);
}

// One line of the pane's results, and the caption above them: the sizes live here, so the caption's columns stand over
// the lines' however a line's label wraps. The name and the value stretch beside two fixed columns, so the value's
// right edge is the row's width less those columns and their gaps, the same on every line.
ui::Node resultColumns(ui::Node const& name, ui::Node const& value, ui::Node const& unit, ui::Node const& evaluation) {
    return ui::row({name.sizing(ui::stretch()),
                    // Beside the name, a stretch value takes an equal share, capped at 10 units where there is room;
                    // where the name's widest segment needs more it gives down to 8, which holds a value and its sign.
                    value.sizing(ui::stretch()).minWidth(8).maxWidth(10),
                    // The unit is its own column beside the value.
                    unit.sizing(ui::fixed(5)),
                    // A fixed width, wide enough for "Out of spec".
                    evaluation.sizing(ui::fixed(10))},
                   {.gap = 1, .align = Align::Center});
}

ui::Node resultLine(Console const& console) {
    Evaluation const evaluation = evaluate(console);
    return resultColumns(
        ui::text({.text = ui::format("{0} · {1}", {ui::row("name"), ui::row("spec")})}),
        ui::textInput({.value = evaluation.shown,
                       .label = ui::format("{0} result", {ui::row("name")}),
                       .align = morph::ui::Align::End,
                       .onCommit = enterResult(console)})
            .readonly(Flag{ui::row("total")})
            // An out of specification value is valid, so the input is outlined, not marked invalid; the evaluation's
            // own tone is `ok` for a value within, which the design draws with no outline.
            .tone(ui::cond(evaluation.outOfSpec, Text{"err"}, Text{"neutral"}))
            .testId("pane-result"),
        layout::muted(ui::row("unit")), layout::tag(evaluation.label, evaluation.tone).testId("pane-evaluation"));
}

ui::Node captionText(char const* text, std::string const& testId,
                     morph::ui::TextAlign align = morph::ui::TextAlign::Start) {
    return ui::text({.text = text, .role = "caption", .align = align}).testId(testId);
}

// The results of the sample in the pane under their caption, ruled off from one another; a sample with none says so.
ui::Node paneResults(Console const& console) {
    auto const mine = ui::filter(console.analytes, "analyte", [&console](ui::AnyHandle const& analyte) {
        return ui::eq(analyte.at("sample"), console.selected);
    });
    Flag const any = ui::call("count", {mine}) > std::int64_t{0};
    // The caption's cells are the lines' columns: "Result" is right-aligned over the inputs' right edge.
    auto const caption = resultColumns(captionText("Analyte · spec", "pane-caption-name"),
                                       captionText("Result", "pane-caption-result", morph::ui::TextAlign::End),
                                       ui::text({.text = ""}), captionText("Evaluation", "pane-caption-evaluation"));
    // 30 px for an input and 8 + 1 for the gaps and the rule: the design's 39 px between lines of one row each.
    return ui::column(
        {ui::column({caption, ui::forEach(mine, {.key = ui::row("key"), .gap = 2, .divided = true},
                                          [&console](ui::DeclScope&) { return ui::Nodes{resultLine(console)}; })
                                  .testId("pane-results")},
                    {.gap = 2, .divided = true})
             .visible(any)
             .testId("pane-result-block"),
         layout::muted("No results to enter yet.").visible(!any)},
        {.gap = 1});
}

ui::Node custodyLines(Console const& console) {
    auto const mine = ui::filter(console.custody, "entry", [&console](ui::AnyHandle const& entry) {
        return ui::eq(entry.at("sample"), console.selected);
    });
    return ui::column({layout::section("Chain of custody"),
                       ui::forEach(mine, {.key = ui::row("key"), .gap = 0},
                                   [](ui::DeclScope&) {
                                       // A toned dot, a strong step name, then the plain rest; the text beside the
                                       // runs is what a client that does not know them draws.
                                       auto const tone = ui::cond(Flag{ui::row("alarm")}, Text{"err"}, Text{"ok"});
                                       return ui::Nodes{ui::text(
                                           {.text = ui::format("● {0} · {1}", {ui::row("step"), ui::row("detail")}),
                                            .spans = ui::spans({ui::toned("● ", tone), ui::strong(ui::row("step")),
                                                                ui::format(" · {0}", {ui::row("detail")})})})};
                                   })
                           .testId("custody")},
                      {.gap = 1});
}

ui::Node rerunDialog(Console const& console) {
    ui::Commands const close = ui::set(console.rerunOpen, false);
    return ui::dialog(
               console.rerunDialog,
               {layout::muted(ui::format("{0} is rerun on HPLC-02 once its suitability passes.", {console.selected})),
                layout::captioned(ui::textInput({.value = console.rerunReason,
                                                 .label = "Reason",
                                                 .mode = "multiline",
                                                 .onChange = ui::set(console.rerunReason, ui::event())}))
                    .required(true)
                    .testId("rerun-reason")},
               {.title = "Request rerun",
                .open = console.rerunOpen,
                .cancel = close,
                .onDismiss = close,
                .actions = {{.id = "cancel", .label = "Cancel", .onClick = close},
                            {.id = "request",
                             .label = "Request rerun",
                             .emphasis = ButtonEmphasis::Primary,
                             .enabled = !ui::isEmpty(ui::call("trim", {console.rerunReason})),
                             .onClick = {ui::notify(ui::format("A rerun of {0} is requested.", {console.selected})),
                                         ui::set(console.rerunReason, std::string{}),
                                         ui::set(console.rerunOpen, false)}}}})
        .sizing(ui::fixed(52))
        .testId("rerun");
}

ui::Node samplePane(Console const& console) {
    auto const last = static_cast<std::int64_t>(kSamples.size()) - 1;
    // The priority is an outlined tag, as in the worklist, so a red outline (STAT) reads apart from a red fill.
    auto const tags = ui::concatLists(
        {ui::list(
             {ui::obj({{"text", field(console, "priority")},
                       {"tone", field(console, "priorityTone")},
                       {"priority", true}}),
              ui::obj(
                  {{"text", field(console, "status")}, {"tone", field(console, "statusTone")}, {"priority", false}})}),
         ui::cond(console.held,
                  ui::list({ui::obj({{"text", "Run on suitability hold"}, {"tone", "err"}, {"priority", false}})}),
                  ui::AnyHandle{std::vector<std::string>{}})});
    // Three blocks ruled off from one another across the pane's width: the sample, its results and custody, and the
    // actions. Each pads itself, so the rules run to the pane's edges. The inset is 8 px.
    auto const identity = ui::column(
        {ui::row(
             // The id is an identifier: a strong run in the mono face, in the text colour.
             {ui::text({.text = console.selected,
                        .spans = ui::spans({ui::styled(console.selected, {.strong = true, .mono = true})})})
                  .sizing(ui::stretch())
                  .testId("pane-id"),
              ui::button({.icon = "nav.back",
                          .onClick = ui::set(console.current, console.current - 1),
                          .shape = ControlShape::Square})
                  .a11y("Previous sample")
                  .enabled(console.current > 0)
                  .testId("previous"),
              ui::button({.icon = "nav.forward",
                          .onClick = ui::set(console.current, console.current + 1),
                          .shape = ControlShape::Square})
                  .a11y("Next sample")
                  .enabled(console.current < last)
                  .testId("next")},
             {.gap = 1, .align = Align::Center}),
         ui::text({.text = ui::format("{0} · lot {1} · {2}", {field(console, "product"), field(console, "lot"),
                                                              field(console, "instrument")})})
             .testId("pane-line"),
         ui::forEach(tags, {.key = ui::row("text"), .axis = "horizontal", .gap = 1, .wrap = true},
                     [](ui::DeclScope&) {
                         Flag const priority{ui::row("priority")};
                         return ui::Nodes{layout::priorityTag(ui::row("text")).visible(priority),
                                          layout::tag(ui::row("text"), ui::row("tone")).visible(!priority)};
                     })
             .testId("pane-tags")},
        {.gap = 2, .padding = ui::padding(2, 2)});
    auto const results = ui::column({paneResults(console), custodyLines(console)},
                                    {.gap = 2, .divided = true, .padding = ui::padding(2, 2)});
    // The dialog sits in the last block: as a child of the ruled column it would be one more shown child, with a rule.
    auto const actions = ui::column(
        {ui::text({.text = kHoldReason, .role = "error"}).visible(console.held).testId("hold-reason"),
         ui::row({ui::button({.label = "Request rerun…", .onClick = ui::set(console.rerunOpen, true)})
                      .enabled(console.held)
                      .testId("rerun-open"),
                  ui::spacer().sizing(ui::stretch()),
                  ui::button({.label = "Save draft",
                              .onClick = ui::notify(ui::format("{0} is saved as a draft.", {console.selected}))}),
                  ui::button({.label = "Submit for review",
                              .emphasis = ButtonEmphasis::Primary,
                              .onClick = ui::notify(ui::format("{0} is submitted for review.", {console.selected}))})
                      .enabled(!console.held)
                      .tooltip(ui::cond(console.held, Text{kHoldReason}, Text{""}))
                      .testId("submit")},
                 {.gap = 1, .align = Align::Center, .wrap = true}),
         rerunDialog(console)},
        {.gap = 2, .padding = ui::padding(2, 2)});
    return ui::column({identity, results, actions}, {.gap = 0, .divided = true})
        .a11y(ui::format("Sample {0}", {console.selected}))
        .testId("sample-pane");
}

// ── Layouts ──────────────────────────────────────────────────────────────────────────────────────────────────────

// The least page height, in units: the alert, the tiles and the charts take about 25 of them, leaving 15 for the
// worklist and the sample pane's splitter. A shorter window scrolls the page instead of squeezing the splitter.
constexpr int kExpandedMinHeight = 40;

ui::Node expandedLayout(Console const& console) {
    // The sample pane takes 38 % of the card, up to 47 units (the design's 360 px), and the worklist the rest, so a
    // wide window gives the table room and the pane stops growing. On the 1000 px window that is about 285 px, which a
    // result's line fits at its narrowest, and the worklist keeps the room its columns need with Status at its floor.
    // The bound sits on the percent pane: the stretching worklist takes whatever is left. The worklist's Test column
    // keeps its full text, and Status, last, takes what remains. The splitter takes the page's height under the
    // charts.
    return ui::column(
               {alert(false), kpis(false),
                ui::row({ui::panel({controlChart()}, {.padding = 2}).sizing(ui::stretch(17)),
                         ui::panel({instruments()}, {.padding = 2}).sizing(ui::stretch(10))},
                        {.gap = 1, .align = Align::Stretch}),
                // The two panes are one card: the splitter fills a panel with no padding, and each pane pads itself.
                ui::panel(
                    {ui::splitter({worklistTabs(console).sizing(ui::stretch()),
                                   // The pane scrolls on its own: its results and chain of custody may be
                                   // taller than what the window leaves the splitter.
                                   ui::column({ui::scroll({samplePane(console)}).sizing(ui::stretch(), ui::stretch())})
                                       .sizing(ui::percent(38))
                                       .maxWidth(47)
                                       .testId("sample-side")},
                                  ui::AnyHandle{"horizontal"})
                         .sizing(ui::stretch(), ui::stretch())
                         .a11y("Worklist and sample")
                         .testId("work-split")},
                    {.padding = 0})
                    .sizing(ui::stretch(), ui::stretch())},
               {.gap = 2})
        .sizing(ui::stretch(), ui::stretch())
        .minHeight(kExpandedMinHeight);
}

ui::Node compactCard() {
    // The id is an identifier: a strong run in the mono face.
    auto const idText = ui::text(
        {.text = ui::row("id"), .spans = ui::spans({ui::styled(ui::row("id"), {.strong = true, .mono = true})})});
    return ui::column(
        {ui::row({idText.sizing(ui::stretch()), dueCell(true)}, {.gap = 1, .align = Align::Center}),
         ui::text({.text = ui::format("{0} · {1}", {ui::row("test"), ui::row("product")})}),
         ui::row({layout::priorityTag(ui::row("priority")), layout::tag(ui::row("status"), ui::row("statusTone"))},
                 {.gap = 1, .wrap = true})},
        {.gap = 1});
}

// Tapping a sample opens it as its own page: the compact result entry of design 08. The card is the item.
ui::Node compactWorklist(Console const& console, ui::AnyHandle const& rows, std::string const& testId) {
    // One white card, its samples ruled off from one another.
    return ui::panel(
        {ui::forEach(rows, {.key = ui::row("id"), .gap = 0, .divided = true},
                     [&console](ui::DeclScope&) {
                         return ui::Nodes{
                             ui::button(
                                 {.label = ui::format("{0} · {1}", {ui::row("id"), ui::row("test")}),
                                  .onClick = {ui::set(console.current, ui::row("index")), open("lims.stub.results")},
                                  .style = morph::ui::ButtonStyle::Item,
                                  .selected = ui::eq(ui::row("index"), console.current),
                                  .children = {compactCard()}})
                                 .testId("open-sample")};
                     })
             .testId(testId)},
        {.padding = 0});
}

ui::Node compactLayout(Console const& console) {
    return ui::column(
        {alert(true), kpis(true),
         ui::panel({controlChart()}, {.title = "Assay control, HPLC-02 · latest run +3.4 SD",
                                      .padding = 2,
                                      .collapsible = true,
                                      .collapsed = true})
             .testId("chart-section"),
         ui::panel({instruments()}, {.title = "Instruments · 1 on hold, 1 calibration due",
                                     .padding = 2,
                                     .collapsible = true,
                                     .collapsed = true})
             .testId("instruments-section"),
         ui::tabs({{.label = "Worklist 38", .children = {compactWorklist(console, console.samples, "worklist")}},
                   {.label = "On hold 18", .children = {compactWorklist(console, heldSamples(console), "on-hold")}},
                   {.label = "Review 4", .children = {reviewList()}}})
             .testId("worklist-tabs"),
         layout::muted("Tapping a sample opens it as its own page, laid out as the compact result entry.")},
        {.gap = 2});
}

}  // namespace

ui::Screen consoleScreen() {
    return ui::screen("lims.stub.console", [](ui::Scope& screen) {
        Console const console = declare(screen);
        screen.title("Overview");
        declareHead(screen, console);
        // The switch stretches so that the expanded root fills the page; the compact layout then scrolls inside it,
        // since a stretching child of the page is not scrolled by the page.
        return layout::byWidth(console.width,
                               ui::scroll({compactLayout(console)}).sizing(ui::stretch(), ui::stretch()),
                               expandedLayout(console))
            .sizing(ui::stretch(), ui::stretch());
    });
}

}  // namespace lims::screens::stub
