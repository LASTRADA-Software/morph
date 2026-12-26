// SPDX-License-Identifier: Apache-2.0

// A field's clipboard text over every kind of field, number format and entry unit: what one field copies, another of
// the same kind reads back as the same value.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <memory>
#include <morph/forms/engine/form_session.hpp>
#include <morph/ui/grid_sources.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "forms_engine_support.hpp"
#include "ui_table_support.hpp"

namespace {

namespace ui = morph::ui;
using morph::forms::FieldKind;
using morph::test::formsengine::Harness;
using Typing = ui::GridSource::Typing;

constexpr std::string_view kSchema = R"({"type":"object","x-submitMode":"explicit","properties":{
    "text":{"type":["string","null"],"x-order":0},
    "note":{"type":["string","null"],"x-order":1,"x-widget":"textarea"},
    "whole":{"type":["integer","null"],"x-order":2},
    "real":{"type":["number","null"],"x-order":3},
    "shown":{"type":["number","null"],"x-order":4,"x-displayDecimals":3},
    "sum":{"type":["object","null"],"x-order":5,"x-decimalPlaces":2},
    "mass":{"type":["object","null"],"x-order":6,"x-decimalPlaces":3,"ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"},
            "x-unitAlternatives":[{"id":"g","display":"g","decimals":1,"num":1,"den":1000},
                                  {"id":"mg","display":"mg","decimals":0,"num":1,"den":1000000}]},
    "len":{"type":["object","null"],"x-order":7,"x-decimalPlaces":1,"ExtUnits":{"unitAscii":"m","unitUnicode":"m"}},
    "flag":{"type":["boolean","null"],"x-order":8},
    "grade":{"type":["integer","null"],"x-order":9,"x-widget":"slider","x-min":0,"x-max":10},
    "at":{"type":["string","null"],"format":"date-time","x-order":10},
    "day":{"type":["string","null"],"format":"date","x-order":11},
    "stamp":{"type":["integer","null"],"x-widget":"epochSeconds","x-order":12},
    "stampDay":{"type":["integer","null"],"x-widget":"epochDays","x-order":13},
    "level":{"enum":["low","high","7"],"x-order":14},
    "room":{"type":["string","null"],"x-order":15,"x-optionsAction":"ListRooms","x-optionValue":"id",
            "x-optionLabel":"name"},
    "bench":{"type":["integer","null"],"x-order":16,"x-optionsAction":"ListRooms","x-optionValue":"no",
            "x-optionLabel":"name"},
    "numbers":{"type":["array","null"],"items":{"type":"number"},"x-order":17},
    "names":{"type":["array","null"],"items":{"type":"string"},"x-order":18},
    "part":{"type":["object","null"],"x-order":19,"properties":{"a":{"type":"string"}}},
    "parts":{"type":["array","null"],"x-order":20,"items":{"type":"object","properties":{"a":{"type":"string"}}}}}})";

struct Case {
    std::string_view member;
    FieldKind kind;
    Typing typing;
    std::vector<std::string_view> values;
};

std::vector<Case> cases() {
    return {{.member = "text", .kind = FieldKind::Text, .typing = Typing::Draft, .values = {R"("a b")", R"("1,5")"}},
            {.member = "note", .kind = FieldKind::Multiline, .typing = Typing::Draft, .values = {R"("one\ntwo")"}},
            {.member = "whole", .kind = FieldKind::Integer, .typing = Typing::Draft, .values = {"0", "-1234567"}},
            {.member = "real", .kind = FieldKind::Number, .typing = Typing::Draft, .values = {"1.5", "-1234.25"}},
            {.member = "shown", .kind = FieldKind::Number, .typing = Typing::Draft, .values = {"1.125", "2000.5"}},
            {.member = "sum",
             .kind = FieldKind::Decimal,
             .typing = Typing::Draft,
             .values = {R"({"num":123450,"den":100,"dp":2})", R"({"num":-1,"den":2,"dp":2})"}},
            {.member = "mass",
             .kind = FieldKind::Quantity,
             .typing = Typing::Draft,
             .values = {R"({"num":1500,"den":1000,"dp":3})", R"({"num":1234567,"den":1000,"dp":3})"}},
            {.member = "len",
             .kind = FieldKind::Quantity,
             .typing = Typing::Draft,
             .values = {R"({"num":15,"den":10,"dp":1})"}},
            {.member = "flag", .kind = FieldKind::Boolean, .typing = Typing::Draft, .values = {"true", "false"}},
            {.member = "grade", .kind = FieldKind::Slider, .typing = Typing::Draft, .values = {"0", "7"}},
            {.member = "at",
             .kind = FieldKind::DateTime,
             .typing = Typing::Instant,
             .values = {R"("2026-07-05T14:30:00Z")"}},
            {.member = "day", .kind = FieldKind::Date, .typing = Typing::Instant, .values = {R"("2026-07-05")"}},
            {.member = "stamp", .kind = FieldKind::EpochDateTime, .typing = Typing::Instant, .values = {"1700000000"}},
            {.member = "stampDay", .kind = FieldKind::EpochDate, .typing = Typing::Instant, .values = {"86400"}},
            {.member = "level", .kind = FieldKind::Enum, .typing = Typing::Nothing, .values = {R"("low")", R"("7")"}},
            {.member = "room",
             .kind = FieldKind::Choice,
             .typing = Typing::Nothing,
             .values = {R"("r1")", R"("12")", R"("r5")", R"("3")"}},
            {.member = "bench", .kind = FieldKind::Choice, .typing = Typing::Nothing, .values = {"1", "3", "5"}},
            {.member = "numbers", .kind = FieldKind::Array, .typing = Typing::Draft, .values = {"[1.5,2]", "[0.25]"}},
            {.member = "names", .kind = FieldKind::Array, .typing = Typing::Draft, .values = {R"(["a, b","c"])"}},
            {.member = "part", .kind = FieldKind::Object, .typing = Typing::Draft, .values = {}},
            {.member = "parts", .kind = FieldKind::ObjectArray, .typing = Typing::Draft, .values = {}}};
}

}  // namespace

// Mutation: in `copiedText`, leave out the unit of an amount in the first unit; it pastes in the unit entered there.
TEST_CASE("grid field text: what a field of any kind copies, another reads back as the same value",
          "[ui][grid][clipboard]") {
    CHECK(ui::detail::typingOf(nullptr) == Typing::Draft);
    for (std::string_view const tag : {"en", "de"}) {
        ui::FormatContext const format = ui::testing::formatFor(tag);
        Harness harness;
        harness.server.optionsWith([](auto const&) {
            return std::optional<std::string>{
                R"([{"id":"r1","no":1,"name":"Room one"},{"id":"12","no":3,"name":"12"},{"id":"r5","no":5,"name":"3"},{"id":"3","no":7,"name":"Store"}])"};
        });
        morph::forms::FormSessionOptions options;
        options.locale = format.numeric;
        auto const from = harness.session("Copies", kSchema, options);
        auto const into = harness.session("Copies", kSchema, options);
        harness.settle();
        for (Case const& each : cases()) {
            INFO(tag << ' ' << each.member);
            auto& source = from->field(each.member);
            auto& target = into->field(each.member);
            REQUIRE(source.spec().kind == each.kind);
            CHECK(ui::detail::typingOf(&source) == each.typing);
            if (each.values.empty()) {
                CHECK(ui::detail::copiedText(source, each.member, format).empty());
            }
            for (std::string_view const value : each.values) {
                INFO(value);
                std::string const body = R"({")" + std::string{each.member} + R"(":)" + std::string{value} + "}";
                for (std::size_t unit = 0; unit < std::max<std::size_t>(source.spec().units.size(), 1); ++unit) {
                    from->prefill(body);
                    harness.settle();
                    if (unit != 0) {
                        source.switchUnit(unit);
                    }
                    into->prefill("{}");
                    harness.settle();
                    // The other field is entered in another unit, so the text has to name its own.
                    if (target.spec().units.size() > 1) {
                        target.switchUnit((unit + 1) % target.spec().units.size());
                    }
                    std::string const copied = ui::detail::copiedText(source, each.member, format);
                    INFO(copied);
                    ui::detail::pasteField(target, copied, format.numeric);
                    harness.settle();
                    CHECK(target.unit().peek() == unit);
                    auto const& sent = source.encoded().get();
                    auto const& read = target.encoded().get();
                    REQUIRE((sent.has_value() && sent->has_value()));
                    REQUIRE((read.has_value() && read->has_value()));
                    CHECK((*read)->value == (*sent)->value);
                }
            }
        }
    }
}
