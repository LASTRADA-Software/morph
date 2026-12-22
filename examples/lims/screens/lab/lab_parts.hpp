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
