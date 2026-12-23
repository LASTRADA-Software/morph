// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/forms/blank_as.hpp>
#include <morph/forms/choice.hpp>
#include <morph/forms/forms.hpp>
#include <morph/forms/layout.hpp>
#include <morph/forms/widget_hints.hpp>
#include <morph/util/datetime.hpp>
#include <morph/util/quantity.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// @file
/// The gallery's form-fields action: one form with every field kind the forms engine draws, in every kind of layout
/// group, with a rule, a computed member and a read-only one.

namespace gallery {

/// @brief The units the form's quantities are entered in.
enum class Unit : std::uint8_t {
    kg,  ///< Mass.
    g,   ///< An entry alternative for mass, 1/1000 kg.
};

/// @brief A closed set, drawn as a dropdown or as radio buttons.
enum class Roast : std::uint8_t {
    Light,   ///< Light.
    Medium,  ///< Medium.
    Dark,    ///< Dark.
};

}  // namespace gallery

/// @brief The units' ids, texts and conversion.
template <>
struct morph::units::UnitTraits<gallery::Unit> {
    /// @brief A unit's id, display text and default places.
    /// @param unit The unit.
    /// @return Its metadata.
    static constexpr morph::units::UnitMeta meta(gallery::Unit unit) noexcept {
        switch (unit) {
            case gallery::Unit::kg:
                return {"kg", "kg", 3};
            case gallery::Unit::g:
            default:
                // `default:` only for -Wswitch-default; every unit is listed, so -Wswitch-enum still names this
                // switch when one is added.
                return {"g", "g", 1};
        }
    }

    /// @brief Grams convert to kilograms, which puts a unit selector on every mass field.
    static constexpr std::array<morph::units::UnitRelation<gallery::Unit>, 1> relations{{
        {gallery::Unit::g, gallery::Unit::kg,
         morph::math::Rational{morph::math::Numerator{1}, morph::math::Denominator{1000},
                               morph::math::DecimalPlaces{3}}},
    }};
};

/// @brief The roasts by name, so the schema states the set.
template <>
struct glz::meta<gallery::Roast> {
    using enum gallery::Roast;
    /// @brief The names.
    static constexpr auto value = glz::enumerate(Light, Medium, Dark);
};

namespace gallery {

/// @brief A mass in kilograms.
using Mass = morph::units::Quantity<Unit::kg, 3>;

/// @brief A nested object: drawn as a panel of its members.
struct Contact {
    /// @brief The contact's name.
    std::string name;
    /// @brief A phone number.
    std::string phone;
};

/// @brief One element of a list of objects.
struct Line {
    /// @brief What the line is.
    std::string item;
    /// @brief How many.
    std::int64_t count = 0;
};

/// @brief Submits the form. Every member may be left out, so any field can be tried alone.
struct SubmitFields {
    /// @brief `Text`.
    std::optional<std::string> text;
    /// @brief `Multiline`: a text edited over several lines.
    morph::forms::Multiline notes;
    /// @brief `Text` that tells a cleared field from an untouched one.
    morph::forms::Blankable<std::string> remark;
    /// @brief `Boolean`.
    bool agreed = false;
    /// @brief `Integer`.
    std::optional<std::int64_t> count;
    /// @brief `Number`: a `double` with a unit and shown places.
    std::optional<double> ratio;
    /// @brief `Decimal`: an exact value at fixed places.
    std::optional<morph::math::Rational> price;
    /// @brief `Quantity`: an exact value with a unit and a unit selector.
    Mass gross;
    /// @brief The packaging's mass, the other input of `net`.
    Mass tare;
    /// @brief Computed from `gross` and `tare`.
    Mass net;
    /// @brief `Slider`: a number on a track.
    morph::forms::Ranged<0, 10, 1> strength;
    /// @brief `Enum` as a dropdown.
    std::optional<Roast> roast;
    /// @brief `Enum` as radio buttons.
    std::optional<Roast> grind;
    /// @brief `Choice`: options fetched by running `ListFacts`.
    morph::forms::Choice<std::int64_t, "Gallery_ListFacts", "id", "label"> fact;
    /// @brief `DateTime`: an instant.
    morph::time::Timestamp takenAt;
    /// @brief `Date`: a calendar date.
    std::optional<std::string> day;
    /// @brief `EpochDateTime`: an instant kept as seconds.
    std::optional<std::int64_t> loggedAt;
    /// @brief `EpochDate`: a calendar date kept as days.
    std::optional<std::int64_t> dueOn;
    /// @brief `Array`: a list of scalars.
    std::vector<std::string> tags;
    /// @brief `Object`: a nested object.
    Contact contact;
    /// @brief `ObjectArray` as one card per element.
    std::vector<Line> lines;
    /// @brief `ObjectArray` as an editable grid.
    std::vector<Line> grid;
    /// @brief A read-only field.
    std::optional<std::string> source;

    /// @brief Every member that is not optional by its type.
    static constexpr std::array optionalFields{
        std::string_view{"notes"},   std::string_view{"agreed"},   std::string_view{"gross"},
        std::string_view{"tare"},    std::string_view{"strength"}, std::string_view{"fact"},
        std::string_view{"takenAt"}, std::string_view{"tags"},     std::string_view{"contact"},
        std::string_view{"lines"},   std::string_view{"grid"}};

    /// @brief Labels, help, and the widgets a member's type does not choose.
    static constexpr std::array fieldMetadata{
        morph::forms::FieldMeta{.field = "text", .help = "One line of text", .placeholder = "Type here"},
        morph::forms::FieldMeta{
            .field = "ratio", .label = "Number", .unit = "%", .decimals = morph::math::DecimalPlaces{2}},
        morph::forms::FieldMeta{.field = "price", .label = "Exact decimal", .decimals = morph::math::DecimalPlaces{2}},
        morph::forms::FieldMeta{.field = "grind", .label = "Roast, as radio buttons", .widget = "radio"},
        morph::forms::FieldMeta{.field = "loggedAt", .widget = "epochSeconds"},
        morph::forms::FieldMeta{.field = "dueOn", .widget = "epochDays"},
        morph::forms::FieldMeta{.field = "grid", .label = "Lines, as a grid", .widget = "grid"},
        morph::forms::FieldMeta{.field = "source", .label = "Read only", .readOnly = true},
    };

    /// @brief The text fields.
    static constexpr std::array<std::string_view, 5> kText{"text", "notes", "remark", "agreed", "source"};
    /// @brief The number fields.
    static constexpr std::array<std::string_view, 7> kNumbers{"count", "ratio", "price",   "gross",
                                                              "tare",  "net",   "strength"};
    /// @brief The option fields.
    static constexpr std::array<std::string_view, 3> kOptions{"roast", "grind", "fact"};
    /// @brief The date fields.
    static constexpr std::array<std::string_view, 4> kDates{"takenAt", "day", "loggedAt", "dueOn"};
    /// @brief The lists and the nested object.
    static constexpr std::array<std::string_view, 4> kNested{"tags", "contact", "lines", "grid"};
    /// @brief One group of each kind at least: a section, tabs that share a bar, and an accordion.
    static constexpr std::array formLayout{
        morph::forms::FieldGroup{.title = "Text", .fields = kText},
        morph::forms::FieldGroup{.title = "Numbers", .kind = morph::forms::GroupKind::Tab, .fields = kNumbers},
        morph::forms::FieldGroup{.title = "Options", .kind = morph::forms::GroupKind::Tab, .fields = kOptions},
        morph::forms::FieldGroup{.title = "Dates", .kind = morph::forms::GroupKind::Tab, .fields = kDates},
        morph::forms::FieldGroup{
            .title = "Lists and objects", .kind = morph::forms::GroupKind::Accordion, .fields = kNested},
    };

    /// @brief The remark is shown once the box is ticked.
    static constexpr auto formRules = morph::forms::ruleList(
        morph::forms::visibleWhen(&SubmitFields::remark, morph::forms::equals(&SubmitFields::agreed, true)));

    /// @brief `net` is `gross` less `tare`.
    static constexpr auto computedFields = morph::forms::computeList(
        morph::forms::computed<&SubmitFields::net, &SubmitFields::gross, &SubmitFields::tare>(
            [](auto const& fields) { return fields.gross - fields.tare; }));

    /// @brief The form has a submit button: with every member optional it would otherwise submit at once.
    static constexpr bool explicitSubmit = true;
};

}  // namespace gallery

/// @brief `day` is a string in the date format, which is what makes it a calendar-date field.
template <>
struct glz::json_schema<gallery::SubmitFields> {
    /// @brief The date format.
    schema day{.format = detail::defined_formats::date};
};
