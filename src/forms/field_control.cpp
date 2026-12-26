// SPDX-License-Identifier: Apache-2.0

// The non-template definitions of <morph/forms/engine/field_control.hpp>.

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <morph/forms/engine/detail/text.hpp>
#include <morph/forms/engine/field_control.hpp>
#include <morph/forms/engine/field_model.hpp>
#include <morph/forms/engine/form_session.hpp>
#include <morph/reactive/control.hpp>
#include <morph/render/locale_format.hpp>
#include <morph/ui/expression.hpp>
#include <morph/ui/view.hpp>
#include <morph/util/datetime.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "../ui/shown_failure.hpp"

namespace morph::forms::detail::engine {

namespace {

/// A slider's track as its control draws it. The control holds integers, so a track whose bounds and step are all
/// integers is drawn over its own values, and any other over its positions 0..N, position i being min + i * step.
struct SliderTrack {
    math::Rational minimum;
    math::Rational maximum;
    math::Rational step;
    /// The last position: the most whole steps that fit between the bounds.
    std::int64_t positions = 0;
    /// The fraction digits of the bounds and the step, which every position's value is written at.
    std::uint32_t places = 0;
    bool integral = false;

    /// The position nearest the draft's value, clamped to the track; 0 for a draft that is not a number.
    [[nodiscard]] std::int64_t positionOf(std::string_view draft) const {
        auto const value = render::parseDecimal(trim(draft), render::NumericLocale{});
        if (!value) {
            return 0;
        }
        auto const offset = math::checkedSub(*value, minimum);
        auto const steps = offset ? math::checkedDiv(*offset, step) : offset;
        auto const half = math::Rational{math::Numerator{1}, math::Denominator{2}, math::DecimalPlaces{1}};
        auto const rounded = steps ? math::checkedAdd(*steps, half) : steps;
        if (!rounded) {
            return 0;
        }
        return std::clamp<std::int64_t>(math::floor(*rounded), 0, positions);
    }

    /// The exact value at @p position, as canonical decimal text.
    [[nodiscard]] std::string valueAt(std::int64_t position) const {
        math::Rational const index{math::Numerator{std::clamp<std::int64_t>(position, 0, positions)},
                                   math::Denominator{1}, math::DecimalPlaces{0}};
        auto const along = math::checkedMul(index, step);
        auto const value = along ? math::checkedAdd(minimum, *along) : along;
        return decimalText(value ? *value : minimum, places);
    }

    /// The exact value @p draft holds: the one at its position, or the draft's own where it lies between positions or
    /// off the track. A draft that is not a number reads as the value at position 0, where it is drawn.
    [[nodiscard]] std::string valueOf(std::string_view draft) const {
        auto const own = render::parseDecimal(trim(draft), render::NumericLocale{});
        std::string const onTrack = valueAt(positionOf(draft));
        return !own || own == render::parseDecimal(onTrack, render::NumericLocale{}) ? onTrack
                                                                                     : std::string{trim(draft)};
    }
};

/// The fraction digits canonical decimal text is written with.
[[nodiscard]] std::uint32_t placesOf(std::string_view canonical) {
    auto const dot = canonical.find('.');
    return dot == std::string_view::npos ? 0U : static_cast<std::uint32_t>(canonical.size() - dot - 1);
}

/// A Slider field's track, or `std::nullopt` when it cannot be drawn as one: a bound or step outside the exact range,
/// or more positions than an `int64` counts. Such a field is drawn as a text input.
[[nodiscard]] std::optional<SliderTrack> sliderTrack(FieldSpec const& spec) {
    auto const minimum = render::parseDecimal(spec.sliderMin, render::NumericLocale{});
    auto const maximum = render::parseDecimal(spec.sliderMax, render::NumericLocale{});
    auto const step = render::parseDecimal(spec.sliderStep, render::NumericLocale{});
    if (!minimum || !maximum || !step) {
        return std::nullopt;
    }
    SliderTrack track{
        .minimum = *minimum,
        .maximum = *maximum,
        .step = *step,
        .positions = 0,
        .places = std::max({placesOf(spec.sliderMin), placesOf(spec.sliderMax), placesOf(spec.sliderStep)}),
        .integral = minimum->isInteger() && maximum->isInteger() && step->isInteger()};
    if (track.integral) {
        return track;
    }
    auto const span = math::checkedSub(*maximum, *minimum);
    auto const steps = span ? math::checkedDiv(*span, *step) : span;
    if (!steps) {
        return std::nullopt;
    }
    track.positions = std::max<std::int64_t>(0, math::floor(*steps));
    return track;
}

}  // namespace

bool saveFailed(FormSession const& session) {
    if (session.lastError() != nullptr) {
        return true;
    }
    std::optional<std::string> const& reply = session.lastReply();
    return reply.has_value() && !session.saves(*reply);
}

std::string failureLine(std::exception_ptr const& error, render::TranslationProvider const& translations,
                        std::string const& bcp47) {
    return "error: " +
           ui::detail::shownFailureText(error, ui::FormatContext{.locale = bcp47, .translations = translations});
}

std::string resultText(FormSession const& session) {
    // The outcome of a save of another record says nothing about the one loaded.
    if (!session.outcomeCurrent()) {
        return {};
    }
    if (std::exception_ptr const error = session.lastError()) {
        return failureLine(error, session.trackedOptions().translations, session.trackedOptions().bcp47);
    }
    std::optional<std::string> const& reply = session.lastReply();
    if (!reply.has_value()) {
        return {};
    }
    std::optional<std::string> const refused = session.refusedBy(*reply);
    return refused ? "error: " + *refused : "ok: " + *reply;
}

std::optional<time::Timestamp> draftInstant(std::string_view text, bool date, int offsetMinutes) {
    std::optional<std::chrono::sys_seconds> local;
    if (date) {
        if (isIsoDate(text)) {
            local = parseWallClock(std::string{text} + "T00:00");
        }
    } else {
        local = parseWallClock(text);
    }
    if (!local) {
        return std::nullopt;
    }
    auto const utc = *local - std::chrono::minutes{date ? 0 : offsetMinutes};
    return time::Timestamp{time::DateTime{std::chrono::time_point_cast<std::chrono::milliseconds>(utc)}};
}

std::string instantDraft(std::optional<time::Timestamp> const& value, bool date, int offsetMinutes) {
    if (!value || !value->hasValue()) {
        return {};
    }
    auto const instant =
        std::chrono::floor<std::chrono::seconds>((**value).value) + std::chrono::minutes{date ? 0 : offsetMinutes};
    std::string const text = formatWallClock(instant);
    return date ? text.substr(0, 10) : text;
}

ui::FieldState fieldState(FieldState const* field) {
    return ui::FieldState{
        .readonly = [field] { return field->readonly().get(); },
        .required = [field] { return field->required().get(); },
        .errors =
            [field] {
                std::optional<std::string> const message = field->shownError();
                return message ? std::vector<std::string>{*message} : std::vector<std::string>{};
            },
        .stale = false,
        .description = [field] { return field->help(); },
    };
}

ui::Common controlCommon(FieldState const* field) {
    ui::Common common{};
    common.testId = "field_" + field->path();
    common.a11y.name = [field] { return field->label(); };
    return common;
}

ui::Node optionSelect(FieldState* field, ui::SelectStyle style) {
    return ui::select(ui::Select{
        .options =
            [field] {
                std::vector<ui::SelectOption> options;
                for (ChoiceOption const& option : field->options()) {
                    options.push_back(ui::SelectOption{.key = ui::Key{option.valueJson}, .label = option.label});
                }
                return options;
            },
        .selected = [field] -> std::optional<ui::Key> {
            std::string_view const selected = trim(field->text().get());
            return selected.empty() ? std::nullopt : std::optional<ui::Key>{ui::Key{std::string{selected}}};
        },
        .onSelect =
            [field](ui::Key const& key) {
                if (auto const* const value = std::get_if<std::string>(&key)) {
                    field->userWrite([&] { field->text().set(*value); });
                }
            },
        .onOpen = [field] { field->openOptions(); },
        .style = style,
        // The cell draws the caption, so the select is told its label and not to show it.
        .label = [field] { return field->label(); },
        .showLabel = false,
        .field = fieldState(field),
        .common = controlCommon(field),
    });
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
ui::Node scalarControl(FormSession& session, FieldState& state) {
    FieldState* const field = &state;
    FieldSpec const& spec = state.spec();
    auto const textInput = [field](ui::TextInputMode mode, std::string unit = {}, ui::Prop<int> decimals = -1) {
        return ui::textInput(ui::TextInput{
            .value = [field] { return field->text().get(); },
            .onChange = [field](std::string text) { field->userWrite([&] { field->text().set(std::move(text)); }); },
            .onSubmit = {},
            .onCommit = {},
            .placeholder = [field] { return field->placeholder(); },
            .mode = mode,
            .unit = std::move(unit),
            .decimals = std::move(decimals),
            .label = [field] { return field->label(); },
            .showLabel = false,
            .field = fieldState(field),
            .common = controlCommon(field),
        });
    };
    // A number's input shows its unit and knows its entry places: an integer's 0, the chosen unit's, a plain
    // number's display places, a decimal's declared ones; -1 where none is declared. A record's places
    // (`FieldState::places`) replace the canonical unit's, or a plain number's, and no other unit's.
    auto const numberInput = [&] {
        if (spec.kind == FieldKind::Integer) {
            return textInput(ui::TextInputMode::SingleLine, spec.unit, 0);
        }
        if (!spec.units.empty()) {
            return textInput(ui::TextInputMode::SingleLine, spec.unit, [field] {
                auto const& units = field->spec().units;
                std::size_t const unit = std::min(field->unit().get(), units.size() - 1);
                std::optional<std::uint32_t> const places = field->places().get();
                return static_cast<int>(unit == 0 && places.has_value() ? *places : units.at(unit).decimals);
            });
        }
        int decimals = -1;
        if (spec.displayDecimals) {
            decimals = static_cast<int>(*spec.displayDecimals);
        } else if (spec.decimalPlaces) {
            decimals = static_cast<int>(*spec.decimalPlaces);
        }
        return textInput(ui::TextInputMode::SingleLine, spec.unit, [field, decimals] {
            std::optional<std::uint32_t> const places = field->places().get();
            return places.has_value() ? static_cast<int>(*places) : decimals;
        });
    };
    auto const dateInput = [&](bool date) {
        int const offset = date ? 0 : session.options().displayOffsetMinutes;
        // The input shows and reads the session's pattern, which it follows; the draft text below stays ISO.
        FormSession const* const owner = &session;
        return ui::dateTimeInput(ui::DateTimeInput{
            .value = [field, date, offset] { return draftInstant(trim(field->text().get()), date, offset); },
            .onChange =
                [field, date, offset](std::optional<time::Timestamp> const& value) {
                    field->userWrite([&] { field->text().set(instantDraft(value, date, offset)); });
                },
            .mode = date ? ui::DateMode::Date : ui::DateMode::DateTime,
            .offsetMinutes = offset,
            .label = [field] { return field->label(); },
            .showLabel = false,
            .field = fieldState(field),
            .common = controlCommon(field),
            .pattern = [owner, date] { return owner->pattern(date); },
        });
    };
    if (spec.kind == FieldKind::Multiline) {
        return textInput(ui::TextInputMode::Multiline);
    }
    if (spec.kind == FieldKind::Integer || spec.kind == FieldKind::Number || spec.kind == FieldKind::Decimal) {
        return numberInput();
    }
    if (spec.kind == FieldKind::Quantity) {
        if (spec.units.size() <= 1) {
            return numberInput();
        }
        std::vector<ui::SelectOption> units;
        units.reserve(spec.units.size());
        for (std::size_t i = 0; i < spec.units.size(); ++i) {
            units.push_back(
                ui::SelectOption{.key = ui::Key{static_cast<std::int64_t>(i)}, .label = spec.units.at(i).display});
        }
        ui::Common unitCommon{};
        unitCommon.testId = "unit_" + field->path();
        unitCommon.a11y.name = [field] { return field->label(); };
        return ui::row(ui::Row{
            .children = {textInput(ui::TextInputMode::SingleLine),
                         ui::select(ui::Select{
                             .options = std::move(units),
                             .selected = [field] -> std::optional<ui::Key> {
                                 return ui::Key{static_cast<std::int64_t>(field->unit().get())};
                             },
                             .onSelect =
                                 [field](ui::Key const& key) {
                                     if (auto const* const index = std::get_if<std::int64_t>(&key);
                                         index != nullptr && *index >= 0) {
                                         field->userWrite(
                                             [&] { field->switchUnit(static_cast<std::size_t>(*index)); });
                                     }
                                 },
                             .style = ui::SelectStyle::Dropdown,
                             // The amount is written in the unit chosen, so a field that takes no edit takes no unit.
                             .field = ui::FieldState{.readonly = fieldState(field).readonly},
                             .common = std::move(unitCommon),
                         })},
            .gap = 4,
        });
    }
    if (spec.kind == FieldKind::Boolean) {
        return ui::checkbox(ui::Checkbox{
            .label = [field] { return field->label(); },
            .checked = [field] { return trim(field->text().get()) == "true"; },
            .onToggle =
                [field](bool checked) { field->userWrite([&] { field->text().set(checked ? "true" : "false"); }); },
            .field = fieldState(field),
            .common = controlCommon(field),
        });
    }
    if (spec.kind == FieldKind::Enum) {
        return optionSelect(field, spec.widget == "radio" ? ui::SelectStyle::Radio : ui::SelectStyle::Dropdown);
    }
    if (spec.kind == FieldKind::Choice) {
        bool const radio = spec.widget == "radio";
        std::vector<ui::Node> children{
            optionSelect(field, radio ? ui::SelectStyle::Radio : ui::SelectStyle::Dropdown),
            ui::busy(ui::Busy{.active = [field] { return field->optionsPending(); }, .label = std::string{}})};
        if (radio) {
            // A radio group is never opened, which is what fetches the options of a row's member and repeats a fetch
            // that failed: the first happens as the group is drawn, the second by a button.
            field->openOptions();
            ui::Button again{.label = [field] { return field->retryLabel(); },
                             .onClick = [field] { field->retryOptions(); }};
            again.common.testId = "retry_" + field->path();
            again.common.visible = [field] { return field->optionsFailed(); };
            children.push_back(ui::button(std::move(again)));
        }
        return ui::row(ui::Row{.children = std::move(children), .gap = 4});
    }
    if (spec.kind == FieldKind::DateTime || spec.kind == FieldKind::EpochDateTime) {
        return dateInput(false);
    }
    if (spec.kind == FieldKind::Date || spec.kind == FieldKind::EpochDate) {
        return dateInput(true);
    }
    if (spec.kind == FieldKind::Slider) {
        if (auto const track = sliderTrack(spec)) {
            if (track->integral) {
                return ui::slider(ui::Slider{
                    .value =
                        [field, start = track->minimum.numerator] {
                            std::string_view const text = trim(field->text().get());
                            std::int64_t value = start;
                            std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), value);
                            return value;
                        },
                    .minimum = track->minimum.numerator,
                    .maximum = track->maximum.numerator,
                    .step = track->step.numerator,
                    .onChange =
                        [field](std::int64_t value) {
                            field->userWrite([&] { field->text().set(std::to_string(value)); });
                        },
                    .field = fieldState(field),
                    .common = controlCommon(field),
                });
            }
            return ui::slider(ui::Slider{
                .value = [field, drawn = *track] { return drawn.positionOf(field->text().get()); },
                .minimum = 0,
                .maximum = track->positions,
                .step = 1,
                .valueText =
                    [field, drawn = *track] {
                        return detail::engine::draftNumber(drawn.valueOf(field->text().get()), field->numberLocale());
                    },
                .onChange =
                    [field, drawn = *track](std::int64_t position) {
                        field->userWrite([&] { field->text().set(drawn.valueAt(position)); });
                    },
                .field = fieldState(field),
                .common = controlCommon(field),
            });
        }
    }
    return textInput(ui::TextInputMode::SingleLine);
}

}  // namespace morph::forms::detail::engine
