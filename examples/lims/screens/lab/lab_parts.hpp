// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/ui/author.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "kit/kit.hpp"
#include "lims/lab/core/types.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/sample_model.hpp"

/// @file
/// What the lab screens share: a table query over the samples, a sample's state as a badge, and the keyed sample
/// instance a screen opens on the sample a person chose.

namespace lims::screens::lab {

namespace ui = morph::ui::author;

/// @brief A `TableQuery` whose one filter keeps the rows whose @p column matches @p entry, as the body of a
///        `ListSamples` query: the engine filters on the server, so a screen never holds the rows it does not show.
/// @param column The column, a member of `SampleView` by its wire name.
/// @param entry  The filter entry, a `FilterEntry` object such as `{"eq": "InProgress"}`.
/// @return The query.
[[nodiscard]] inline ui::AnyHandle samplesWhere(std::string const& column, ui::AnyHandle const& entry) {
    return ui::obj(
        {{"filters", ui::obj({{"columns", ui::obj({{column, ui::obj({{"include", ui::list({entry})}})}})}})}});
}

/// @brief The query of the samples in one state.
/// @param state The state's name, as `SampleView::state` carries it.
/// @return The query.
[[nodiscard]] inline ui::AnyHandle samplesIn(std::string_view state) {
    return samplesWhere("state", ui::obj({{"eq", std::string{state}}}));
}

/// @brief A sample's state in words, in the tone the lab reads it by.
/// @param state The state's name.
/// @return The badge.
[[nodiscard]] inline ui::Node stateBadge(ui::AnyHandle const& state) {
    return kit::statusBadge<SampleState>(state, {{"Received", "info"},
                                                 {"InProgress", "info"},
                                                 {"ToBeVerified", "warn"},
                                                 {"Published", "ok"},
                                                 {"Rejected", "err"}});
}

/// @brief The sample a screen works on: the shared `SampleModel` instance keyed by the chosen sample, attached to it.
struct OpenedSample {
    /// @brief The alias, keyed by the chosen sample's id.
    ui::ModelHandle<SampleModel> model;
    /// @brief The attachment, which every action on the instance needs first.
    ui::MutationHandle<OpenSample> open;
    /// @brief Whether the instance is attached to the chosen sample.
    ui::Handle<bool> ready;
};

/// @brief Binds the alias `sample` to the instance of @p sampleId and attaches it whenever the choice changes.
///
/// `SampleModel` is keyed by sample, so every screen showing a sample shares its instance and sees its replies. The
/// instance answers nothing until `OpenSample` attaches it, so the screen reads and writes only while `ready`.
/// @param screen   The screen.
/// @param sampleId The chosen sample's id, or `null` for none.
/// @return The alias, its attachment and whether it is attached.
[[nodiscard]] inline OpenedSample openOn(ui::Scope& screen, ui::AnyHandle const& sampleId) {
    auto const model = screen.model<SampleModel>("sample", {.instance = sampleId});
    auto const opened = screen.state<ui::Any>("opened");
    auto const open = screen.mutation<OpenSample>(
        "open", model, {.body = {{&OpenSample::sampleId, sampleId}}, .onSuccess = {ui::set(opened, sampleId)}});
    screen.watch(sampleId, ui::ifThen(ui::engaged(sampleId), ui::run(open)));
    return OpenedSample{.model = model, .open = open, .ready = ui::engaged(sampleId) && ui::eq(opened, sampleId)};
}

/// @brief The banner that says why the screen's last read or write failed, in the model's words for a refusal; hidden
///        while nothing failed.
/// @param errors The `error()` of each query and mutation the banner speaks for, the first failed one shown.
/// @return The banner.
[[nodiscard]] inline ui::Node failureBanner(std::vector<ui::AnyHandle> const& errors) {
    auto const error = ui::coalesce(errors);
    return ui::banner({.tone = ui::AnyHandle{"err"}, .text = error}).visible(ui::engaged(error)).testId("failure");
}

/// @brief Why a query's or mutation's last run failed: a refusal worded from the catalogue, any other failure in the
///        error's own words.
/// @param handle The query or mutation.
/// @return The text, `null` while it has not failed.
template <typename Handle>
[[nodiscard]] ui::AnyHandle failureOf(Handle const& handle) {
    return ui::cond(ui::engaged(handle.refusal()), ui::AnyHandle{ui::refusalText(handle.refusal())},
                    ui::AnyHandle{handle.error()});
}

/// @brief The date and time of @p instant, as the screens show one.
/// @param instant The instant.
/// @return The text, in the session's locale.
[[nodiscard]] inline ui::Handle<std::string> moment(ui::AnyHandle const& instant) {
    return ui::call<std::string>("dateTime", {instant});
}

/// @brief A muted line of text.
/// @param text The text.
/// @return The node.
[[nodiscard]] inline ui::Node muted(ui::AnyHandle const& text) { return ui::text({.text = text, .role = "muted"}); }

/// @brief A required text field with its caption above it, writing what is typed to @p value.
/// @param value  The state the field edits.
/// @param label  The caption.
/// @param testId The field's test id.
/// @return The field.
[[nodiscard]] inline ui::Node textField(ui::Handle<std::string> const& value, ui::AnyHandle const& label,
                                        std::string const& testId) {
    return ui::textInput({.value = value, .label = label, .onChange = ui::set(value, ui::event())})
        .with("showLabel", ui::AnyHandle{true})
        .required(true)
        .testId(testId);
}

/// @brief A required date field, or a date and time field, with its caption above it, writing the instant to @p value.
/// @param value  The state the field edits, `null` while empty.
/// @param label  The caption.
/// @param testId The field's test id.
/// @param mode   `date` or `dateTime`.
/// @return The field.
[[nodiscard]] inline ui::Node dateField(ui::AnyHandle const& value, ui::AnyHandle const& label,
                                        std::string const& testId, std::string const& mode) {
    return ui::dateTimeInput({.value = value, .label = label, .mode = mode, .onChange = ui::set(value, ui::event())})
        .with("showLabel", ui::AnyHandle{true})
        .required(true)
        .testId(testId);
}

/// @brief A required choice among rows, with its caption above it, writing the chosen row's id to @p value.
/// @param rows   The rows, each with an `id` and a `name`.
/// @param value  The state the field edits, `null` while nothing is chosen.
/// @param label  The caption.
/// @param testId The field's test id.
/// @return The field.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- the rows, the state and the caption of one field
[[nodiscard]] inline ui::Node choiceField(ui::AnyHandle const& rows, ui::AnyHandle const& value,
                                          ui::AnyHandle const& label, std::string const& testId) {
    auto const options = ui::map(rows, "item", [](ui::AnyHandle const& item) {
        return ui::obj({{"key", item.at("id")}, {"label", item.at("name")}});
    });
    return ui::select({.options = options, .selected = value, .label = label, .onChoose = ui::set(value, ui::event())})
        .with("showLabel", ui::AnyHandle{true})
        .required(true)
        .testId(testId);
}

/// @brief The row of @p rows whose `id` is @p wanted, or `null`.
/// @param rows   The rows.
/// @param wanted The id.
/// @return The row.
[[nodiscard]] inline ui::AnyHandle rowOf(ui::AnyHandle const& rows, ui::AnyHandle const& wanted) {
    return ui::call("first", {ui::filter(rows, "item", [&wanted](ui::AnyHandle const& item) -> ui::AnyHandle {
                        return ui::eq(item.at("id"), wanted);
                    })});
}

/// @brief A screen of a list beside what was chosen from it: side by side on a wide window, one above the other on a
///        phone.
/// @param screen The screen.
/// @param list   The list.
/// @param detail What was chosen.
/// @return The switch between the two layouts.
[[nodiscard]] inline ui::Node listAndDetail(ui::Scope& screen, ui::Node const& list, ui::Node const& detail) {
    return ui::byWidth(kit::width(screen), {ui::column({list, detail}, {.gap = 2})},
                       {ui::row({list.sizing(ui::percent(35)), detail.sizing(ui::stretch())},
                                {.gap = 2, .align = morph::ui::Align::Start})});
}

/// @brief A text cell showing one member of its row.
/// @param member The member's wire name.
/// @return The cell.
[[nodiscard]] inline ui::Node cell(std::string const& member) { return ui::text({.text = ui::row(member)}); }

/// @brief The columns a list of samples shows: the reference, the state and when the sample was registered.
///
/// The reference and the day stretch and may go narrower than their headers, so the three fit a phone; the state
/// keeps its badge whole.
/// @return The columns.
[[nodiscard]] inline std::vector<ui::TableColumn> queueColumns() {
    return {{.name = "reference",
             .label = "Reference",
             .width = ui::stretch(2),
             .cell = cell("reference"),
             .shrink = true},
            {.name = "state", .label = "State", .width = ui::content(), .cell = stateBadge(ui::row("state"))},
            {.name = "registeredAt",
             .label = "Registered",
             .width = ui::stretch(),
             .cell = ui::text({.text = kit::day(ui::row("registeredAt"))}),
             .wrap = false,
             .shrink = true}};
}

}  // namespace lims::screens::lab
