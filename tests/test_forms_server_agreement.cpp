// SPDX-License-Identifier: Apache-2.0
//
// One suite for the two implementations of "is this input acceptable": the form (FormSession, over the served schema)
// and the server (the dispatch path, over the action type). Each row types into a real form built from
// `schemaJson<A>()` and sends a hand-written body, which is what a client without a form would send for the same
// input, to both wire paths: a client bridge (`BridgeHandler::executeJson`) and a RemoteServer.
//
// A row's verdict is one of a closed set, and none of them lets a form accept what the server refuses. A row the form
// refuses and the server takes says why, so every place where the form is the stricter one is written down here.

#include <algorithm>
#include <array>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/forms/blank_as.hpp>
#include <morph/forms/choice.hpp>
#include <morph/forms/engine/form_session.hpp>
#include <morph/forms/forms.hpp>
#include <morph/forms/widget_hints.hpp>
#include <morph/util/datetime.hpp>
#include <morph/util/quantity.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "forms_engine_support.hpp"
#include "test_support.hpp"

namespace forms_agreement {

using morph::forms::FieldMeta;
using morph::math::DecimalPlaces;
using morph::math::Denominator;
using morph::math::Numerator;
using morph::math::Rational;

enum class Unit : std::uint8_t { percent, kilogram, gram };

enum class Grade : std::uint8_t { low, high };

}  // namespace forms_agreement

template <>
struct morph::units::UnitTraits<forms_agreement::Unit> {
    using Unit = forms_agreement::Unit;

    static constexpr UnitMeta meta(Unit unit) noexcept {
        switch (unit) {
            case Unit::percent:
                return {.id = "agree_percent", .display = "%", .defaultDecimals = 1};
            case Unit::kilogram:
                return {.id = "agree_kg", .display = "kg", .defaultDecimals = 3};
            case Unit::gram:
                return {.id = "agree_g", .display = "g", .defaultDecimals = 1};
            default:  // a value outside the enumeration
                return {.id = "?", .display = "?", .defaultDecimals = 1};
        }
    }

    static constexpr QuantityBounds bounds(Unit unit) noexcept {
        using morph::math::DecimalPlaces;
        using morph::math::Denominator;
        using morph::math::Numerator;
        using morph::math::Rational;
        std::int64_t const most = unit == Unit::percent ? 100 : 1'000'000;
        return {.min = Rational{Numerator{0}, Denominator{1}, DecimalPlaces{1}},
                .max = Rational{Numerator{most}, Denominator{1}, DecimalPlaces{1}}};
    }

    static constexpr std::array<UnitRelation<Unit>, 1> relations{
        {{.from = Unit::gram,
          .to = Unit::kilogram,
          .fromTo = morph::math::Rational{morph::math::Numerator{1}, morph::math::Denominator{1000},
                                          morph::math::DecimalPlaces{3}}}}};
};

template <>
struct glz::meta<forms_agreement::Grade> {
    using enum forms_agreement::Grade;
    static constexpr auto value = glz::enumerate(low, high);
};

namespace forms_agreement {

using Share = morph::units::Quantity<Unit::percent>;
using Mass = morph::units::Quantity<Unit::kilogram>;

/// A quantity whose field states a range that starts inside its unit's and ends past it.
struct NarrowShareAction {
    Share share;

    static constexpr std::array fieldMetadata{FieldMeta{
        .field = "share", .minimum = Rational{20, DecimalPlaces{0}}, .maximum = Rational{500, DecimalPlaces{0}}}};

    [[nodiscard]] bool validate() const { return morph::forms::allFieldBoundsSatisfied(*this); }
};

struct TextAction {
    std::string name;
    std::optional<std::string> note;

    [[nodiscard]] bool validate() const { return !name.empty(); }
};

struct RemarkAction {
    std::int32_t id = 0;
    morph::forms::Blankable<std::string> remark;
};

struct NotesAction {
    morph::forms::Multiline notes;

    [[nodiscard]] bool validate() const { return !notes.value.empty(); }
};

struct CountAction {
    std::int32_t count = 0;

    static constexpr std::array fieldMetadata{FieldMeta{.field = "count",
                                                        .minimum = Rational{2, DecimalPlaces{0}},
                                                        .maximum = Rational{8, DecimalPlaces{0}},
                                                        .multipleOf = Rational{2, DecimalPlaces{0}}}};

    [[nodiscard]] bool validate() const { return morph::forms::allFieldBoundsSatisfied(*this); }
};

struct WidthsAction {
    std::optional<std::uint8_t> narrow;
    std::optional<std::int64_t> wide;
    std::optional<std::uint64_t> widest;
};

struct RatioAction {
    double ratio = 0;

    static constexpr std::array fieldMetadata{FieldMeta{
        .field = "ratio", .minimum = Rational{0, DecimalPlaces{0}}, .maximum = Rational{1, DecimalPlaces{0}}}};

    [[nodiscard]] bool validate() const { return ratio >= 0 && ratio <= 1; }
};

struct RateAction {
    Rational rate;

    static constexpr std::array fieldMetadata{FieldMeta{.field = "rate",
                                                        .minimum = Rational{0, DecimalPlaces{0}},
                                                        .maximum = Rational{5, DecimalPlaces{0}},
                                                        .decimals = DecimalPlaces{2}}};

    [[nodiscard]] bool validate() const { return morph::forms::allFieldBoundsSatisfied(*this); }
};

struct ShareAction {
    Share share;

    [[nodiscard]] bool validate() const { return morph::forms::allRequiredEngaged(*this); }
};

struct MassAction {
    Mass mass;

    [[nodiscard]] bool validate() const { return morph::forms::allRequiredEngaged(*this); }
};

struct FlagAction {
    bool agreed = false;
    std::optional<bool> extra;
};

struct GradeAction {
    Grade grade = Grade::low;
};

struct SlotAction {
    morph::forms::Choice<std::int64_t, "Test_FormsAgreement_ListSlots"> slot;

    [[nodiscard]] bool validate() const { return morph::forms::allRequiredEngaged(*this); }
};

struct WhenAction {
    morph::time::Timestamp when;

    [[nodiscard]] bool validate() const { return morph::forms::allRequiredEngaged(*this); }
};

struct EpochAction {
    std::int64_t at = 0;
    std::int64_t day = 0;

    static constexpr std::array fieldMetadata{FieldMeta{.field = "at", .widget = "epochSeconds"},
                                              FieldMeta{.field = "day", .widget = "epochDays"}};
};

struct LevelAction {
    morph::forms::Ranged<0, 100, 5> level;

    [[nodiscard]] bool validate() const { return morph::forms::allRequiredEngaged(*this); }
};

struct ListsAction {
    std::vector<std::string> tags;
    std::vector<std::int32_t> counts;
};

struct ItemsAction {
    std::vector<float> ratios;
    std::vector<Grade> grades;
    std::array<std::int32_t, 2> pair{};
};

struct Sample {
    std::string label;
    Share share;
};

struct NestedAction {
    Sample sample;

    [[nodiscard]] bool validate() const { return !sample.label.empty() && sample.share.hasValue(); }
};

struct RowsAction {
    std::vector<Sample> rows;

    [[nodiscard]] bool validate() const {
        return std::ranges::all_of(rows, [](Sample const& row) { return !row.label.empty() && row.share.hasValue(); });
    }
};

struct OrderAction {
    std::optional<std::int32_t> pieces;
    std::optional<std::int32_t> price;
    std::optional<std::string> reason;
    std::optional<std::int32_t> total;

    static constexpr auto computedFields = morph::forms::computeList(
        morph::forms::computed<&OrderAction::total, &OrderAction::pieces, &OrderAction::price>(
            [](auto const& order) { return order.pieces.value_or(0) * order.price.value_or(0); }));

    static constexpr auto formRules = morph::forms::ruleList(
        morph::forms::requiredWhen(&OrderAction::reason, morph::forms::engaged(&OrderAction::pieces)));

    [[nodiscard]] bool validate() const { return morph::forms::allRulesSatisfied(*this); }
};

// Answers every action with the action the server worked with, so a reply is what the server understood.
struct EchoModel {
    static TextAction execute(TextAction const& action) { return action; }
    static RemarkAction execute(RemarkAction const& action) { return action; }
    static NotesAction execute(NotesAction const& action) { return action; }
    static CountAction execute(CountAction const& action) { return action; }
    static WidthsAction execute(WidthsAction const& action) { return action; }
    static RatioAction execute(RatioAction const& action) { return action; }
    static RateAction execute(RateAction const& action) { return action; }
    static ShareAction execute(ShareAction const& action) { return action; }
    static NarrowShareAction execute(NarrowShareAction const& action) { return action; }
    static MassAction execute(MassAction const& action) { return action; }
    static FlagAction execute(FlagAction const& action) { return action; }
    static GradeAction execute(GradeAction const& action) { return action; }
    static SlotAction execute(SlotAction const& action) { return action; }
    static WhenAction execute(WhenAction const& action) { return action; }
    static EpochAction execute(EpochAction const& action) { return action; }
    static LevelAction execute(LevelAction const& action) { return action; }
    static ListsAction execute(ListsAction const& action) { return action; }
    static ItemsAction execute(ItemsAction const& action) { return action; }
    static NestedAction execute(NestedAction const& action) { return action; }
    static RowsAction execute(RowsAction const& action) { return action; }
    static OrderAction execute(OrderAction const& action) { return action; }
};

}  // namespace forms_agreement

BRIDGE_REGISTER_MODEL(forms_agreement::EchoModel, "Test_FormsAgreement_Echo")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::TextAction, "Test_FormsAgreement_Text")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::RemarkAction, "Test_FormsAgreement_Remark")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::NotesAction, "Test_FormsAgreement_Notes")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::CountAction, "Test_FormsAgreement_Count")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::WidthsAction, "Test_FormsAgreement_Widths")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::RatioAction, "Test_FormsAgreement_Ratio")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::RateAction, "Test_FormsAgreement_Rate")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::ShareAction, "Test_FormsAgreement_Share")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::NarrowShareAction,
                       "Test_FormsAgreement_NarrowShare")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::MassAction, "Test_FormsAgreement_Mass")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::FlagAction, "Test_FormsAgreement_Flag")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::GradeAction, "Test_FormsAgreement_Grade")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::SlotAction, "Test_FormsAgreement_Slot")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::WhenAction, "Test_FormsAgreement_When")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::EpochAction, "Test_FormsAgreement_Epoch")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::LevelAction, "Test_FormsAgreement_Level")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::ListsAction, "Test_FormsAgreement_Lists")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::ItemsAction, "Test_FormsAgreement_Items")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::NestedAction, "Test_FormsAgreement_Nested")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::RowsAction, "Test_FormsAgreement_Rows")
BRIDGE_REGISTER_ACTION(forms_agreement::EchoModel, forms_agreement::OrderAction, "Test_FormsAgreement_Order")

namespace {

using namespace forms_agreement;
using morph::forms::FieldKind;

/// What the two sides say of one input.
enum class Verdict : std::uint8_t {
    BothAccept,      ///< The form submits, and the server takes both bodies as the same action.
    BothRefuse,      ///< The form is not ready, and the server refuses the hand-written body.
    FormIsStricter,  ///< The form is not ready although the server takes the body; the row says why.
};

/// One thing a person does to the form.
struct Step {
    std::string path;  ///< The field, or the collection when @ref addsRow is set.
    // NOLINTNEXTLINE(readability-redundant-member-init): rows leave it out of their designated initializers.
    std::string text{};    ///< What is typed.
    std::size_t unit = 0;  ///< The unit picked first, an index into the field's units.
    bool addsRow = false;  ///< Adds a row to the collection instead of typing.
};

struct Row {
    std::string_view name;
    std::string action;  ///< The action type, without the shared prefix.
    std::function<std::string()> schema;
    std::vector<Step> steps;
    std::string wire;  ///< The same input as a client without a form would send it.
    Verdict verdict = Verdict::BothAccept;
    // NOLINTNEXTLINE(readability-redundant-member-init): rows leave it out of their designated initializers.
    std::string field{};  ///< The field that carries @ref code.
    // NOLINTNEXTLINE(readability-redundant-member-init): rows leave it out of their designated initializers.
    std::string code{};  ///< The form's reason; empty when a required field is only blank.
    // NOLINTNEXTLINE(readability-redundant-member-init): as above.
    std::string_view why{};  ///< Why the two sides differ, when they do.
};

template <typename Action>
Row rowOf(std::string_view name, std::string const& action, std::vector<Step> const& steps, std::string const& wire) {
    return {.name = name,
            .action = action,
            .schema = [] { return morph::forms::schemaJson<Action>(); },
            .steps = steps,
            .wire = wire};
}

Row refused(Row row, std::string field, std::string code) {
    row.verdict = Verdict::BothRefuse;
    row.field = std::move(field);
    row.code = std::move(code);
    return row;
}

Row stricter(Row row, std::string field, std::string code, std::string_view why) {
    row = refused(std::move(row), std::move(field), std::move(code));
    row.verdict = Verdict::FormIsStricter;
    row.why = why;
    return row;
}

constexpr std::string_view kRounds = "the dispatch path rounds a finer Quantity to the declared places";
constexpr std::string_view kEntryPlaces = "a bare Rational's declared places limit entry and are not a wire rule";
constexpr std::string_view kNoEmptyState = "a missing member keeps its default, and this one has no empty state";

std::vector<Row> textRows() {
    return {
        rowOf<TextAction>("text", "Text", {{.path = "name", .text = "Ada"}}, R"({"name":"Ada"})"),
        rowOf<TextAction>("text with an optional second one", "Text",
                          {{.path = "name", .text = "Ada"}, {.path = "note", .text = R"(say "hi"\)"}},
                          R"({"name":"Ada","note":"say \"hi\"\\"})"),
        refused(rowOf<TextAction>("a required text left blank", "Text", {}, R"({"name":""})"), "name", ""),
        rowOf<RemarkAction>("a text that may be cleared, filled", "Remark",
                            {{.path = "id", .text = "1"}, {.path = "remark", .text = "x"}},
                            R"({"id":1,"remark":"x"})"),
        rowOf<RemarkAction>("a text that may be cleared, cleared", "Remark",
                            {{.path = "id", .text = "1"}, {.path = "remark", .text = "x"}, {.path = "remark"}},
                            R"({"id":1,"remark":null})"),
        rowOf<NotesAction>("a text of two lines", "Notes", {{.path = "notes", .text = "one\ntwo"}},
                           R"({"notes":"one\ntwo"})"),
        refused(rowOf<NotesAction>("a required multiline text left blank", "Notes", {}, R"({"notes":""})"), "notes",
                ""),
    };
}

std::vector<Row> numberRows() {
    auto const count = [](std::string_view name, std::string const& text) {
        return rowOf<CountAction>(name, "Count", {{.path = "count", .text = text}}, R"({"count":)" + text + "}");
    };
    auto const width = [](std::string_view name, std::string const& path, std::string const& text) {
        return rowOf<WidthsAction>(name, "Widths", {{.path = path, .text = text}},
                                   R"({")" + path + R"(":)" + text + "}");
    };
    auto const ratio = [](std::string_view name, std::string const& text) {
        return rowOf<RatioAction>(name, "Ratio", {{.path = "ratio", .text = text}}, R"({"ratio":)" + text + "}");
    };
    auto const rate = [](std::string_view name, std::string text, std::string const& wire) {
        return rowOf<RateAction>(name, "Rate", {{.path = "rate", .text = std::move(text)}},
                                 R"({"rate":)" + wire + "}");
    };
    return {
        count("an integer within its declared bounds", "4"),
        count("an integer at its declared minimum", "2"),
        count("an integer at its declared maximum", "8"),
        refused(count("an integer below its declared minimum", "0"), "count", "below-minimum"),
        refused(count("an integer above its declared maximum", "10"), "count", "above-maximum"),
        refused(count("an integer between two allowed steps", "3"), "count", "not-a-multiple"),
        refused(count("an integer with a fraction", "4.5"), "count", "malformed"),
        refused(count("letters in an integer", "four"), "count", "malformed"),
        refused(count("an integer beyond its 32 bits", "4294967300"), "count", "above-maximum"),
        width("the largest 8-bit value", "narrow", "255"),
        refused(width("one more than 8 bits hold", "narrow", "256"), "narrow", "above-maximum"),
        refused(width("a negative unsigned value", "narrow", "-1"), "narrow", "below-minimum"),
        width("the largest signed 64-bit value", "wide", "9223372036854775807"),
        width("the smallest signed 64-bit value", "wide", "-9223372036854775808"),
        refused(width("one more than signed 64 bits hold", "wide", "9223372036854775808"), "wide", "above-maximum"),
        width("the largest unsigned 64-bit value", "widest", "18446744073709551615"),
        refused(width("one more than unsigned 64 bits hold", "widest", "18446744073709551616"), "widest",
                "above-maximum"),
        ratio("a plain number", "0.25"),
        refused(ratio("a plain number above its maximum", "1.5"), "ratio", "above-maximum"),
        refused(ratio("letters in a plain number", "half"), "ratio", "malformed"),
        rate("a decimal", "1.25", R"({"num":125,"den":100,"dp":2})"),
        refused(rate("a decimal above its maximum", "5.01", R"({"num":501,"den":100,"dp":2})"), "rate",
                "above-maximum"),
        refused(rate("letters in a decimal", "much", R"("much")"), "rate", "malformed"),
        stricter(rate("a decimal with too many places", "1.255", R"({"num":1255,"den":1000,"dp":3})"), "rate",
                 "too-precise", kEntryPlaces),
    };
}

std::vector<Row> quantityRows() {
    auto const share = [](std::string_view name, std::string text, std::string const& wire) {
        return rowOf<ShareAction>(name, "Share", {{.path = "share", .text = std::move(text)}},
                                  R"({"share":)" + wire + "}");
    };
    auto const narrow = [](std::string_view name, std::string text, std::string wire) {
        return rowOf<NarrowShareAction>(name, "NarrowShare", {{.path = "share", .text = std::move(text)}},
                                        R"({"share":)" + std::move(wire) + "}");
    };
    return {
        share("a quantity", "12.5", R"({"num":125,"den":10,"dp":1})"),
        share("a quantity at its unit's maximum", "100", R"({"num":100,"den":1,"dp":1})"),
        refused(share("a quantity above its unit's maximum", "100.1", R"({"num":1001,"den":10,"dp":1})"), "share",
                "above-maximum"),
        refused(share("a quantity below its unit's minimum", "-0.1", R"({"num":-1,"den":10,"dp":1})"), "share",
                "below-minimum"),
        narrow("a quantity within its field's narrower range", "20", R"({"num":20,"den":1,"dp":1})"),
        refused(narrow("a quantity below its field's minimum", "15", R"({"num":15,"den":1,"dp":1})"), "share",
                "below-minimum"),
        refused(narrow("a quantity its field allows and its unit does not", "101", R"({"num":101,"den":1,"dp":1})"),
                "share", "above-maximum"),
        refused(share("letters in a quantity", "much", R"("much")"), "share", "malformed"),
        refused(share("a required quantity left blank", "", "null"), "share", ""),
        stricter(share("a quantity with too many places", "12.55", R"({"num":1255,"den":100,"dp":2})"), "share",
                 "too-precise", kRounds),
        rowOf<MassAction>("a quantity entered in another unit", "Mass",
                          {{.path = "mass", .text = "1234.5", .unit = 1}},
                          R"({"mass":{"num":12345,"den":10000,"dp":4}})"),
    };
}

std::vector<Row> choiceRows() {
    auto const level = [](std::string_view name, std::string const& text) {
        return rowOf<LevelAction>(name, "Level", {{.path = "level", .text = text}}, R"({"level":)" + text + "}");
    };
    return {
        rowOf<FlagAction>("a checked box", "Flag", {{.path = "agreed", .text = "true"}}, R"({"agreed":true})"),
        rowOf<FlagAction>("a required box left alone", "Flag", {}, R"({"agreed":false})"),
        refused(rowOf<FlagAction>("a word for a box", "Flag", {{.path = "agreed", .text = "banana"}},
                                  R"({"agreed":"banana"})"),
                "agreed", "malformed"),
        rowOf<GradeAction>("an option of a closed set", "Grade", {{.path = "grade", .text = R"("high")"}},
                           R"({"grade":"high"})"),
        refused(rowOf<GradeAction>("a value outside a closed set", "Grade", {{.path = "grade", .text = R"("top")"}},
                                   R"({"grade":"top"})"),
                "grade", "not-an-option"),
        stricter(rowOf<GradeAction>("a required closed set left blank", "Grade", {}, "{}"), "grade", "",
                 kNoEmptyState),
        rowOf<SlotAction>("a fetched option", "Slot", {{.path = "slot", .text = "9007199254740993"}},
                          R"({"slot":9007199254740993})"),
        refused(rowOf<SlotAction>("a required choice left blank", "Slot", {}, R"({"slot":null})"), "slot", ""),
        refused(rowOf<SlotAction>("a choice that is not JSON", "Slot", {{.path = "slot", .text = "{no"}},
                                  R"({"slot":{no})"),
                "slot", ""),
        level("a slider's value", "50"),
        level("a slider's last value", "100"),
        refused(level("a word for a slider", "loud"), "level", "malformed"),
        level("a value past a slider's track, which bounds the handle alone", "105"),
    };
}

std::vector<Row> dateRows() {
    auto const epoch = [](std::string_view name, std::string instant, std::string day, std::string const& wire) {
        return rowOf<EpochAction>(
            name, "Epoch", {{.path = "at", .text = std::move(instant)}, {.path = "day", .text = std::move(day)}},
            wire);
    };
    return {
        rowOf<WhenAction>("an instant", "When", {{.path = "when", .text = "2026-07-05T14:30"}},
                          R"({"when":"2026-07-05T14:30:00Z"})"),
        refused(rowOf<WhenAction>("a day that does not exist", "When", {{.path = "when", .text = "2026-02-30T10:00"}},
                                  R"({"when":"2026-02-30T10:00:00Z"})"),
                "when", "malformed"),
        refused(rowOf<WhenAction>("a required instant left blank", "When", {}, R"({"when":null})"), "when", ""),
        epoch("epoch seconds and days", "1970-01-02T00:00", "1969-12-31", R"({"at":86400,"day":-1})"),
        refused(epoch("a word for epoch seconds", "noon", "1970-01-01", R"({"at":"noon","day":0})"), "at",
                "malformed"),
        refused(epoch("a word for epoch days", "1970-01-01T00:00", "today", R"({"at":0,"day":"today"})"), "day",
                "malformed"),
    };
}

std::vector<Row> compositeRows() {
    auto const rows = [](std::string_view name, std::string label, std::string share, std::string const& wire) {
        return rowOf<RowsAction>(name, "Rows",
                                 {{.path = "rows", .addsRow = true},
                                  {.path = "rows[0].label", .text = std::move(label)},
                                  {.path = "rows[0].share", .text = std::move(share)}},
                                 wire);
    };
    auto const nested = [](std::string_view name, std::string label, std::string share, std::string const& wire) {
        return rowOf<NestedAction>(
            name, "Nested",
            {{.path = "sample.label", .text = std::move(label)}, {.path = "sample.share", .text = std::move(share)}},
            wire);
    };
    auto const items = [](std::string_view name, std::string ratios, std::string grades, std::string pair,
                          std::string const& wire) {
        return rowOf<ItemsAction>(name, "Items",
                                  {{.path = "ratios", .text = std::move(ratios)},
                                   {.path = "grades", .text = std::move(grades)},
                                   {.path = "pair", .text = std::move(pair)}},
                                  wire);
    };
    return {
        items("lists of numbers and of grades, and a pair", "0.5, 2", "low, high", "1, 2",
              R"({"ratios":[0.5,2],"grades":["low","high"],"pair":[1,2]})"),
        refused(items("an item beyond a float", "1" + std::string(39, '0'), "low", "1, 2",
                      R"({"ratios":[1)" + std::string(39, '0') + R"(],"grades":["low"],"pair":[1,2]})"),
                "ratios", "above-maximum"),
        refused(items("an item that is no grade", "0.5", "low, middle", "1, 2",
                      R"({"ratios":[0.5],"grades":["low","middle"],"pair":[1,2]})"),
                "grades", "not-an-option"),
        refused(
            items("a pair of three", "0.5", "low", "1, 2, 3", R"({"ratios":[0.5],"grades":["low"],"pair":[1,2,3]})"),
            "pair", "too-long"),
        items("a pair of one, whose second value keeps its default", "0.5", "low", "1",
              R"({"ratios":[0.5],"grades":["low"],"pair":[1]})"),
        rowOf<ListsAction>("lists of texts and of integers", "Lists",
                           {{.path = "tags", .text = "red, green"}, {.path = "counts", .text = "1, 2, 30"}},
                           R"({"tags":["red","green"],"counts":[1,2,30]})"),
        refused(rowOf<ListsAction>("a word in a list of integers", "Lists",
                                   {{.path = "tags", .text = "red"}, {.path = "counts", .text = "1, x"}},
                                   R"({"tags":["red"],"counts":[1,"x"]})"),
                "counts", "malformed"),
        refused(rowOf<ListsAction>("an item beyond 32 bits in a list of integers", "Lists",
                                   {{.path = "tags", .text = "red"}, {.path = "counts", .text = "1, 4294967296"}},
                                   R"({"tags":["red"],"counts":[1,4294967296]})"),
                "counts", "above-maximum"),
        refused(rowOf<ListsAction>("an item below the least 32 bits hold in a list", "Lists",
                                   {{.path = "tags", .text = "red"}, {.path = "counts", .text = "1, -2147483649"}},
                                   R"({"tags":["red"],"counts":[1,-2147483649]})"),
                "counts", "below-minimum"),
        nested("a nested object", "a", "5", R"({"sample":{"label":"a","share":{"num":5,"den":1,"dp":1}}})"),
        refused(nested("a nested quantity above its unit's maximum", "a", "101",
                       R"({"sample":{"label":"a","share":{"num":101,"den":1,"dp":1}}})"),
                "sample.share", "above-maximum"),
        refused(nested("a nested object with a required member blank", "a", "", R"({"sample":{"label":"a"}})"),
                "sample.share", ""),
        stricter(nested("a nested quantity with too many places", "a", "5.55",
                        R"({"sample":{"label":"a","share":{"num":555,"den":100,"dp":2}}})"),
                 "sample.share", "too-precise", kRounds),
        rowOf<RowsAction>("a collection without rows", "Rows", {}, R"({"rows":[]})"),
        rows("a collection row", "a", "5", R"({"rows":[{"label":"a","share":{"num":5,"den":1,"dp":1}}]})"),
        refused(rows("a row's quantity above its unit's maximum", "a", "101",
                     R"({"rows":[{"label":"a","share":{"num":101,"den":1,"dp":1}}]})"),
                "rows[0].share", "above-maximum"),
        refused(rows("a row with a required cell blank", "", "5",
                     R"({"rows":[{"label":"","share":{"num":5,"den":1,"dp":1}}]})"),
                "rows[0].label", ""),
        stricter(rows("a row's quantity with too many places", "a", "5.55",
                      R"({"rows":[{"label":"a","share":{"num":555,"den":100,"dp":2}}]})"),
                 "rows[0].share", "too-precise", kRounds),
    };
}

std::vector<Row> ruleRows() {
    return {
        rowOf<OrderAction>(
            "a rule that holds, and a computed field a client sent wrong", "Order",
            {{.path = "pieces", .text = "3"}, {.path = "price", .text = "4"}, {.path = "reason", .text = "stock"}},
            R"({"pieces":3,"price":4,"reason":"stock","total":99})"),
        refused(rowOf<OrderAction>("a field a rule requires left blank", "Order",
                                   {{.path = "pieces", .text = "3"}, {.path = "price", .text = "4"}},
                                   R"({"pieces":3,"price":4})"),
                "reason", ""),
    };
}

std::vector<Row> allRows() {
    std::vector<Row> all;
    for (auto const& group :
         {textRows(), numberRows(), quantityRows(), choiceRows(), dateRows(), compositeRows(), ruleRows()}) {
        all.insert(all.end(), group.begin(), group.end());
    }
    return all;
}

std::string actionId(Row const& row) { return "Test_FormsAgreement_" + row.action; }

/// What a server path made of a body: the action it worked with, or nothing when it refused.
struct Served {
    std::optional<std::string> action;
    std::string refusal;
};

/// The two paths a body takes from the wire into a model.
class Servers {
public:
    [[nodiscard]] Served overBridge(std::string const& actionType, std::string const& body) {
        try {
            return {.action = morph::testing::awaitValueOn(_owner, _handler.executeJson(actionType, body)),
                    .refusal = {}};
        } catch (std::exception const& error) {
            return {.action = std::nullopt, .refusal = error.what()};
        }
    }

    [[nodiscard]] Served overRemote(std::string const& actionType, std::string const& body) {
        auto const registered = morph::wire::decode(
            _remote->handleInline(morph::wire::encode(morph::wire::makeRegister("Test_FormsAgreement_Echo"))));
        REQUIRE(registered.kind == "ok");
        morph::wire::Envelope execute;
        execute.kind = "execute";
        execute.callId = 1;
        execute.modelId = registered.modelId;
        execute.modelType = "Test_FormsAgreement_Echo";
        execute.actionType = actionType;
        execute.body = body;
        morph::testing::WaitReply reply;
        _remote->handle(morph::wire::encode(execute), std::ref(reply));
        REQUIRE(reply.await());
        if (reply.env.kind == "ok") {
            return {.action = reply.env.body, .refusal = {}};
        }
        return {.action = std::nullopt, .refusal = reply.env.message};
    }

private:
    morph::exec::ThreadPoolExecutor _pool{1};
    morph::exec::MainThreadExecutor _owner;
    morph::bridge::Bridge _bridge{std::make_unique<morph::backend::LocalBackend>(_pool), _owner};
    morph::bridge::BridgeHandler<EchoModel> _handler{_bridge, &_owner};
    std::shared_ptr<morph::backend::RemoteServer> _remote = std::make_shared<morph::backend::RemoteServer>(_pool);
};

/// A form for a row's action, with the row's steps done.
class FilledForm {
public:
    explicit FilledForm(Row const& row) {
        _harness.server.optionsWith([](morph::test::formsengine::Call const&) {
            return std::optional<std::string>{R"([{"id":1,"name":"One"},{"id":9007199254740993,"name":"Big"}])"};
        });
        _form = _harness.session(actionId(row), row.schema());
        _harness.settle();
        for (Step const& step : row.steps) {
            auto& field = _form->field(step.path);
            if (step.addsRow) {
                field.addRow();
                _harness.settle();
                continue;
            }
            if (step.unit != 0) {
                REQUIRE(step.unit < field.spec().units.size());
                field.unit().set(step.unit);
            }
            _harness.type(*_form, step.path, step.text);
        }
    }

    [[nodiscard]] morph::forms::FormSession& session() const { return *_form; }

private:
    morph::test::formsengine::Harness _harness;
    std::unique_ptr<morph::forms::FormSession> _form;
};

// NOLINTNEXTLINE(misc-no-recursion): fields nest, and the schema reader bounds their depth.
void collectKinds(std::span<morph::forms::FieldSpec const> specs, std::set<FieldKind>& kinds) {
    for (auto const& spec : specs) {
        kinds.insert(spec.kind);
        collectKinds(spec.children, kinds);
    }
}

}  // namespace

// Mutation: hold an integer to no bounds in encodeInteger, or leave out the bounds, the options or the greatest length
// in encodeArray (the form submits what the server refuses), or take enforceQuantityBounds out of the dispatch path (a
// unit's bounds are kept by no side).
TEST_CASE("forms and server: one input gets one verdict from the form and from both server paths",
          "[forms-engine][agreement]") {
    Servers servers;
    for (Row const& row : allRows()) {
        INFO(row.name << "\n  hand-written body: " << row.wire);
        FilledForm const filled{row};
        auto& form = filled.session();
        auto const body = form.body();
        bool const accepted = row.verdict == Verdict::BothAccept;
        bool const served = row.verdict == Verdict::BothAccept || row.verdict == Verdict::FormIsStricter;
        CHECK(form.ready() == accepted);
        CHECK(body.has_value() == accepted);
        if (!accepted && !row.code.empty()) {
            auto const error = form.field(row.field).error().get();
            CHECK((error ? error->code : std::string{"no error"}) == row.code);
        }
        for (auto const serve : {&Servers::overBridge, &Servers::overRemote}) {
            INFO((serve == &Servers::overBridge ? "over the bridge" : "over the remote server"));
            Served const byHand = (servers.*serve)(actionId(row), row.wire);
            INFO("the server's refusal: " << byHand.refusal);
            CHECK(byHand.action.has_value() == served);
            // What a form submits, the server answers as it answers the same input written by hand.
            if (body) {
                INFO("the form's body: " << *body);
                Served const byForm = (servers.*serve)(actionId(row), *body);
                INFO("the server's refusal of it: " << byForm.refusal);
                CHECK(byForm.action.has_value() == served);
                CHECK(byForm.action == byHand.action);
            }
        }
    }
}

// Mutation: let the remote server word a QuantityDecodeError as an internal error.
TEST_CASE("forms and server: a refusal of a quantity past its unit's bounds names the field on both paths",
          "[forms-engine][agreement]") {
    Servers servers;
    std::string const body = R"({"rows":[{"label":"a","share":{"num":101,"den":1,"dp":1}}]})";
    CHECK(servers.overBridge("Test_FormsAgreement_Rows", body).refusal.contains("rows[0].share"));
    CHECK(servers.overRemote("Test_FormsAgreement_Rows", body).refusal.contains("rows[0].share"));
}

TEST_CASE("forms and server: the rows cover every kind of field, accepted and refused", "[forms-engine][agreement]") {
    std::set<FieldKind> seen;
    std::set<FieldKind> refusedKinds;
    std::set<std::string_view> names;
    for (Row const& row : allRows()) {
        INFO(row.name);
        CHECK(names.insert(row.name).second);
        CHECK((row.verdict == Verdict::FormIsStricter) == !row.why.empty());
        FilledForm const filled{row};
        collectKinds(filled.session().model().fields(), seen);
        if (row.verdict == Verdict::BothRefuse || row.verdict == Verdict::FormIsStricter) {
            refusedKinds.insert(filled.session().field(row.field).spec().kind);
        }
    }
    // An object or a collection is refused through a member, so its own kind carries no reason.
    std::set<FieldKind> const throughMembers{FieldKind::Object, FieldKind::ObjectArray};
    for (auto const kind : {FieldKind::Text, FieldKind::Multiline, FieldKind::Integer, FieldKind::Number,
                            FieldKind::Decimal, FieldKind::Quantity, FieldKind::Boolean, FieldKind::Enum,
                            FieldKind::Choice, FieldKind::DateTime, FieldKind::EpochDateTime, FieldKind::EpochDate,
                            FieldKind::Slider, FieldKind::Array, FieldKind::Object, FieldKind::ObjectArray}) {
        INFO(morph::forms::fieldKindName(kind));
        CHECK(seen.contains(kind));
        CHECK((refusedKinds.contains(kind) || throughMembers.contains(kind)));
    }
    // No C++ member emits `format: date`, so no action type can put this kind on both sides.
    CHECK_FALSE(seen.contains(FieldKind::Date));
}
