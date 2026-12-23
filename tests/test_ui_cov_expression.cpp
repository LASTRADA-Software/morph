// SPDX-License-Identifier: Apache-2.0

// expr/1 over inputs a document can only compute or spell wrongly: each case is an expression, the names it reads, the
// value it gives as JSON and the reports it makes.

#include <catch2/catch_test_macros.hpp>
#include <glaze/glaze.hpp>
#include <morph/ui/expression.hpp>
#include <morph/ui/value.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace ui = morph::ui;

namespace {

// An expression's value as JSON text, then ` | ` and the reason of each report; `refused: ` and the reason when the
// parser refuses it.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an expression, then the names it reads, as JSON text.
std::string run(std::string_view expr, std::string_view names = "{}") {
    auto const json = ui::parseJson(expr);
    REQUIRE(json.has_value());
    auto const parsed = ui::parseExpression(*json);
    if (!parsed) {
        return "refused: " + parsed.error().reason;
    }
    ui::StaticEnvironment env;
    auto const namesJson = ui::parseJson(names);
    REQUIRE(namesJson.has_value());
    auto const record = ui::valueFromJson(*namesJson);
    REQUIRE(record.has_value());
    env.names = *record->asRecord();
    std::string out = glz::write_json(ui::valueToJson(ui::evaluate(**parsed, env))).value_or("?");
    for (ui::Refusal const& report : env.diagnostics) {
        out += " | " + report.reason;
    }
    return out;
}

struct Case {
    std::string_view expr;
    std::string_view names;
    std::string_view expected;
};

}  // namespace

TEST_CASE("cov expression: arguments a document can only compute are reported and give null", "[ui][expr][cov][r3]") {
    for (
        Case const& item : std::vector<Case>{
            {.expr = R"({"fn":"money","args":[5,"EUR","code"]})", .names = R"({})", .expected = R"("5.00 EUR")"},
            {.expr = R"({"fn":"money","args":[5,"EUR","symbol"]})", .names = R"({})", .expected = R"("5.00 EUR")"},
            {.expr = R"({"fn":"money","args":[5,"EUR","words"]})",
             .names = R"({})",
             .expected = R"(null | `money`'s form is "symbol" or "code")"},
            {.expr = R"({"fn":"money","args":[5,"EUR",7]})",
             .names = R"({})",
             .expected = R"(null | `money`'s form is "symbol" or "code")"},
            {.expr = R"({"fn":"money","args":["x","EUR"]})",
             .names = R"({})",
             .expected = R"(null | `money` takes an amount and a currency code)"},
            {.expr = R"({"fn":"parseDecimal","args":["1.5",19]})",
             .names = R"({})",
             .expected = R"(null | `parseDecimal` takes text and places from 0 to 18)"},
            {.expr = R"({"fn":"parseDecimal","args":["1.5",-1]})",
             .names = R"({})",
             .expected = R"(null | `parseDecimal` takes text and places from 0 to 18)"},
            {.expr = R"({"fn":"parseDecimal","args":[5,2]})",
             .names = R"({})",
             .expected = R"(null | `parseDecimal` takes text and places from 0 to 18)"},
            {.expr = R"({"fn":"parseDecimal","args":["1.5","x"]})",
             .names = R"({})",
             .expected = R"(null | `parseDecimal` takes text and places from 0 to 18)"},
            {.expr = R"({"fn":"dateRange","args":["2026-10-20","2026-10-24"]})",
             .names = R"({})",
             .expected = R"("20–24 Oct 2026")"},
            {.expr = R"({"fn":"dateRange","args":["2026-10-20","2026-13-40"]})",
             .names = R"({})",
             .expected = R"(null | `dateRange` takes two dates, timestamps or ISO text)"},
            {.expr = R"({"fn":"dateRange","args":["2026-10-20",""]})", .names = R"({})", .expected = R"(null)"},
            {.expr = R"({"fn":"dateRange","args":["","2026-10-20"]})", .names = R"({})", .expected = R"(null)"},
            {.expr = R"({"fn":"dateRange","args":["2026-10-20",5]})",
             .names = R"({})",
             .expected = R"(null | `dateRange` takes two dates, timestamps or ISO text)"},
            {.expr = R"({"fn":"dateRange","args":["2026-10-20","2026-1x-20"]})",
             .names = R"({})",
             .expected = R"(null | `dateRange` takes two dates, timestamps or ISO text)"},
            {.expr = R"({"fn":"dateRange","args":["2026-10-20","2026-10-24T10:00:00Z"]})",
             .names = R"({})",
             .expected = R"("20–24 Oct 2026")"},
            {.expr = R"({"fn":"dateAdd","args":["2026-01-01",1,"fortnights"]})",
             .names = R"({})",
             .expected = R"(null | `dateAdd` takes a date, a timestamp or ISO text, an int and a unit)"},
            {.expr = R"({"fn":"dateAdd","args":[5,1,"days"]})",
             .names = R"({})",
             .expected = R"(null | `dateAdd` takes a date, a timestamp or ISO text, an int and a unit)"},
            {.expr = R"({"fn":"refusalText","args":[{"ref":"r"}]})",
             .names = R"({"r":{"code":"a.b","args":[{"name":"x","value":"1"},5,{"name":"y"}]}})",
             .expected =
                 R"("This was refused." | an argument of the message is a record of a string `name` and `value`)"},
            {.expr = R"({"fn":"refusalText","args":[{"ref":"r"}]})",
             .names = R"({"r":5})",
             .expected = R"(null | `refusalText` takes a refusal, a record with a string `code`)"},
            {.expr = R"({"fn":"refusalText","args":[{"ref":"r"}]})",
             .names = R"({"r":{"code":3}})",
             .expected = R"(null | `refusalText` takes a refusal, a record with a string `code`)"},
            {.expr = R"({"fn":"refusalText","args":[{"ref":"r"}]})",
             .names = R"({"r":{"code":"a.b","args":"x"}})",
             .expected = R"("This was refused." | the catalogue has no message for the refusal code `a.b`)"},
            {.expr = R"({"t":"k","fallback":"hello {$n}","args":{"n":"1"}})",
             .names = R"({})",
             .expected = R"("hello 1")"},
            {.expr = R"({"t":"k","fallback":"hello {$n}","args":{"expr":{"ref":"l"}}})",
             .names = R"({"l":[{"name":"n","value":"2"}]})",
             .expected = R"("hello 2")"},
            {.expr = R"({"t":"k","fallback":"hello {n}","args":{"n":"1"}})",
             .names = R"({})",
             .expected =
                 R"("hello {n}" | the fallback is outside the ui/1 subset: only variable placeholders `{$name}` are in the ui/1 subset)"},
            {.expr = R"({"t":"k","fallback":"hello {n}","args":{"expr":{"ref":"l"}}})",
             .names = R"({"l":[{"name":"n","value":"1"},3]})",
             .expected = R"("hello {n}" | an argument of the message is a record of a string `name` and `value`)"},
            {.expr = R"({"t":"k","fallback":"hello {n}","args":{"expr":{"ref":"l"}}})",
             .names = R"({"l":5})",
             .expected = R"(null | the arguments of `t` are a record, or a list of `{name, value}` records)"},
            {.expr = R"({"t":{"expr":{"ref":"k"}},"fallback":"f"})",
             .names = R"({"k":"key"})",
             .expected = R"("f" | the catalogue has no message for the key `key`)"},
            {.expr = R"({"t":{"expr":{"bogus":1}},"fallback":"f"})",
             .names = R"({})",
             .expected = R"(refused: `bogus` is not an expression form of expr/1)"},
            {.expr = R"({"t":"k"})",
             .names = R"({})",
             .expected = R"(refused: `t` needs its `fallback` text as a string)"},
            {.expr = R"({"t":"k","fallback":"f","args":{"expr":{"bogus":1}}})",
             .names = R"({})",
             .expected = R"(refused: `bogus` is not an expression form of expr/1)"},
            {.expr = R"({"t":"k","fallback":"f","args":{"n":{"bogus":1}}})",
             .names = R"({})",
             .expected = R"(refused: `bogus` is not an expression form of expr/1)"},
            {.expr = R"({"fn":"sort","args":[1,2,3]})",
             .names = R"({})",
             .expected = R"(refused: the function `sort` is not in expr/1)"}}) {
        INFO(item.expr << " with " << item.names);
        CHECK(run(item.expr, item.names) == item.expected);
    }
}

TEST_CASE("cov expression: the functions give null and report what they cannot compute", "[ui][expr][cov][r3]") {
    for (
        Case const& item : std::vector<Case>{
            {.expr = R"({"fn":"add","args":[1,"x"]})",
             .names = "{}",
             .expected = R"(null | an arithmetic operand is not a number)"},
            {.expr = R"({"fn":"add","args":[9223372036854775807,1]})",
             .names = "{}",
             .expected = R"(null | the result overflows)"},
            {.expr = R"({"fn":"sub","args":[-9223372036854775807,9223372036854775807]})",
             .names = "{}",
             .expected = R"(null | the result overflows)"},
            {.expr = R"({"fn":"mul","args":[9223372036854775807,2]})",
             .names = "{}",
             .expected = R"(null | the result overflows)"},
            {.expr = R"({"fn":"div","args":[1,0]})", .names = "{}", .expected = R"(null | division by zero)"},
            {.expr = R"({"fn":"div","args":[1,"x"]})",
             .names = "{}",
             .expected = R"(null | an arithmetic operand is not a number)"},
            {.expr = R"({"fn":"div","args":[7,2]})", .names = "{}", .expected = R"({"num":7,"den":2,"dp":0})"},
            {.expr = R"({"fn":"neg","args":["x"]})", .names = "{}", .expected = R"(null | `neg` takes a number)"},
            {.expr = R"({"fn":"neg","args":[-9223372036854775807]})",
             .names = "{}",
             .expected = R"(9223372036854775807)"},
            {.expr = R"({"fn":"abs","args":["x"]})", .names = "{}", .expected = R"(null | `abs` takes a number)"},
            {.expr = R"({"fn":"abs","args":[-3]})", .names = "{}", .expected = R"(3)"},
            {.expr = R"({"fn":"abs","args":[{"lit":{"num":-5,"den":2,"dp":1}}]})",
             .names = "{}",
             .expected = R"({"num":5,"den":2,"dp":1})"},
            {.expr = R"({"fn":"round","args":[{"lit":{"num":15,"den":10,"dp":1}},0]})",
             .names = "{}",
             .expected = R"({"num":2,"den":1,"dp":0})"},
            {.expr = R"({"fn":"round","args":[{"lit":{"num":25,"den":10,"dp":1}},0,"halfUp"]})",
             .names = "{}",
             .expected = R"({"num":3,"den":1,"dp":0})"},
            {.expr = R"({"fn":"round","args":[{"lit":{"num":25,"den":10,"dp":1}},19]})",
             .names = "{}",
             .expected = R"(null | `round` takes a number and places from 0 to 18)"},
            {.expr = R"({"fn":"round","args":["x",1]})",
             .names = "{}",
             .expected = R"(null | `round` takes a number and places from 0 to 18)"},
            {.expr = R"({"fn":"sqrt","args":[-4,2]})",
             .names = "{}",
             .expected = R"(null | the square root of a negative number)"},
            {.expr = R"({"fn":"sqrt","args":["x",2]})",
             .names = "{}",
             .expected = R"(null | `sqrt` takes a plain number, places from 0 to 18 and a rounding mode)"},
            {.expr = R"({"fn":"sqrt","args":[16,0]})", .names = "{}", .expected = R"({"num":4,"den":1,"dp":0})"},
            {.expr = R"({"fn":"sqrt","args":[{"lit":{"num":1,"den":4,"dp":2}},2]})",
             .names = "{}",
             .expected = R"({"num":1,"den":2,"dp":2})"},
            {.expr = R"({"fn":"stdev","args":[{"lit":[1,2,3,4]},3]})",
             .names = "{}",
             .expected = R"({"num":1291,"den":1000,"dp":3})"},
            {.expr = R"({"fn":"stdev","args":[{"lit":[9223372036854775807,1]},2]})",
             .names = "{}",
             .expected = R"(null | the statistics overflow)"},
            {.expr = R"({"fn":"stdev","args":[{"lit":[3000000000,1,2]},2]})",
             .names = "{}",
             .expected = R"({"num":17320508067,"den":10,"dp":2})"},
            {.expr =
                 R"({"fn":"stdev","args":[{"lit":[{"num":9223372036854775807,"den":3,"dp":0},{"num":1,"den":7,"dp":0}]},4]})",
             .names = "{}",
             .expected = R"(null | the statistics overflow)"},
            {.expr = R"({"fn":"stdev","args":[5,2]})",
             .names = "{}",
             .expected = R"(null | the statistics take a list, places from 0 to 18 and a rounding mode)"},
            {.expr = R"({"fn":"stdev","args":[{"lit":[1,2]},2,"halfUp"]})",
             .names = "{}",
             .expected = R"({"num":71,"den":100,"dp":2})"},
            {.expr = R"({"fn":"stdev","args":[{"lit":[1,2]},18]})",
             .names = "{}",
             .expected = R"({"num":176776695296636881,"den":250000000000000000,"dp":18})"},
            {.expr = R"({"fn":"rsd","args":[{"lit":[0,0]},2]})",
             .names = "{}",
             .expected = R"(null | the RSD of values whose mean is zero)"},
            {.expr = R"({"fn":"rsd","args":[{"lit":[10,12,14]},2]})",
             .names = "{}",
             .expected = R"({"num":1667,"den":100,"dp":2})"},
            {.expr = R"({"fn":"rsd","args":[{"lit":[1,2]},19]})",
             .names = "{}",
             .expected = R"(null | the statistics take a list, places from 0 to 18 and a rounding mode)"},
            {.expr = R"({"fn":"mean","args":[{"lit":[]}]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"mean","args":[{"lit":[1,"x"]}]})",
             .names = "{}",
             .expected = R"(null | an element is not a number)"},
            {.expr = R"({"fn":"mean","args":[{"lit":[1,2]}]})", .names = "{}", .expected = R"(2)"},
            {.expr = R"({"fn":"mean","args":[5]})", .names = "{}", .expected = R"(null | the argument is not a list)"},
            {.expr = R"({"fn":"sum","args":[{"lit":[9223372036854775807,1]}]})",
             .names = "{}",
             .expected = R"(null | the sum overflows)"},
            {.expr = R"({"fn":"sum","args":[{"lit":[1,null,2]}]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"min","args":[{"lit":[]}]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"max","args":[{"lit":[1,"a"]}]})",
             .names = "{}",
             .expected = R"(null | the elements are not of one comparable kind)"},
            {.expr = R"({"fn":"min","args":[{"lit":[3,1,2]}]})", .names = "{}", .expected = R"(1)"},
            {.expr = R"({"fn":"count","args":[5]})",
             .names = "{}",
             .expected = R"(null | the argument is not a list)"},
            {.expr = R"({"fn":"first","args":[{"lit":[]}]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"first","args":["x"]})",
             .names = "{}",
             .expected = R"(null | the argument is not a list)"},
            {.expr = R"({"fn":"length","args":[5]})", .names = "{}", .expected = R"(null | `length` takes a string)"},
            {.expr = R"({"fn":"length","args":["héllo"]})", .names = "{}", .expected = R"(5)"},
            {.expr = R"({"fn":"trim","args":[5]})", .names = "{}", .expected = R"(null | `trim` takes a string)"},
            {.expr = R"({"fn":"trim","args":["  x "]})", .names = "{}", .expected = R"("x")"},
            {.expr = R"({"fn":"concat","args":["a",5,null,true]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"includes","args":[5,1]})",
             .names = "{}",
             .expected = R"(null | the first argument is not a list)"},
            {.expr = R"({"fn":"includes","args":[{"lit":[1,2]},2]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"indexOf","args":[5,1]})",
             .names = "{}",
             .expected = R"(null | the first argument is not a list)"},
            {.expr = R"({"fn":"indexOf","args":[{"lit":[1,2]},3]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"slice","args":[{"lit":[1,2,3]},1]})", .names = "{}", .expected = R"([2,3])"},
            {.expr = R"({"fn":"slice","args":[{"lit":[1,2,3]},-1,2]})",
             .names = "{}",
             .expected = R"(null | `slice` takes a list, a start and a count of 0 or more)"},
            {.expr = R"({"fn":"slice","args":[{"lit":[1,2,3]},2,1]})", .names = "{}", .expected = R"([3])"},
            {.expr = R"({"fn":"slice","args":[{"lit":[1,2,3]},0,9]})", .names = "{}", .expected = R"([1,2,3])"},
            {.expr = R"({"fn":"slice","args":["x",0,1]})",
             .names = "{}",
             .expected = R"(null | `slice` takes a list, a start and a count of 0 or more)"},
            {.expr = R"({"fn":"concatLists","args":[{"lit":[1]},5]})",
             .names = "{}",
             .expected = R"(null | `concatLists` takes lists)"},
            {.expr = R"({"fn":"concatLists","args":[{"lit":[1]},{"lit":[2]}]})",
             .names = "{}",
             .expected = R"([1,2])"},
            {.expr = R"({"fn":"number","args":["x"]})",
             .names = "{}",
             .expected = R"(null | `number` takes a number)"},
            {.expr = R"({"fn":"number","args":["12.5"]})",
             .names = "{}",
             .expected = R"(null | `number` takes a number)"},
            {.expr = R"({"fn":"number","args":[true]})",
             .names = "{}",
             .expected = R"(null | `number` takes a number)"},
            {.expr = R"({"fn":"stdev","args":[{"lit":[1000000000000,1,2,3000000000000]},18]})",
             .names = "{}",
             .expected = R"(null | the statistics overflow)"},
            {.expr = R"({"fn":"rsd","args":[{"lit":[1000000000000,1,2,3000000000000]},18]})",
             .names = "{}",
             .expected = R"(null | the statistics overflow)"},
            {.expr = R"({"fn":"rsd","args":[{"lit":[{"num":5,"den":1,"dp":0},-5]},2]})",
             .names = "{}",
             .expected = R"(null | the RSD of values whose mean is zero)"},
            {.expr =
                 R"({"fn":"stdev","args":[{"lit":[{"num":1,"den":1,"dp":0,"unit":"kg"},{"num":3,"den":1,"dp":0,"unit":"g"}]},2]})",
             .names = "{}",
             .expected = R"(null | the elements' units do not convert)"},
            {.expr = R"({"fn":"stdev","args":[{"lit":[1,{"num":3,"den":1,"dp":0,"unit":"g"}]},2]})",
             .names = "{}",
             .expected = R"(null | quantities and plain numbers do not combine)"},
            {.expr = R"({"fn":"format","args":["{0} and {1}",1]})",
             .names = "{}",
             .expected = R"(null | `format`'s template has a placeholder with no argument)"},
            {.expr = R"({"fn":"format","args":[5,1]})",
             .names = "{}",
             .expected = R"(null | `format`'s template is a string)"},
            {.expr = R"({"fn":"format","args":["{0}",{"lit":[1]}]})",
             .names = "{}",
             .expected = R"(null | `format` cannot show argument 2)"},
            {.expr = R"({"fn":"date","args":["2026-10-20","long"]})", .names = "{}", .expected = R"("2026-10-20")"},
            {.expr = R"({"fn":"date","args":[5]})",
             .names = "{}",
             .expected = R"(null | the date functions take a date, a timestamp or ISO text, and a style)"},
            {.expr = R"({"fn":"date","args":["2026-02-30"]})",
             .names = "{}",
             .expected = R"(null | the date functions take a date, a timestamp or ISO text, and a style)"},
            {.expr = R"({"fn":"dateTime","args":["2026-10-20T10:00:00Z","short"]})",
             .names = "{}",
             .expected = R"("2026-10-20 10:00")"},
            {.expr = R"({"fn":"dateTime","args":["nope"]})",
             .names = "{}",
             .expected = R"(null | the date functions take a date, a timestamp or ISO text, and a style)"},
            {.expr = R"({"fn":"dateAdd","args":["2026-01-31",1,"months"]})",
             .names = "{}",
             .expected = R"("2026-02-28")"},
            {.expr = R"({"fn":"dateAdd","args":["2026-01-31","x","months"]})",
             .names = "{}",
             .expected = R"(null | `dateAdd` takes a date, a timestamp or ISO text, an int and a unit)"},
            {.expr = R"({"fn":"dateAdd","args":["2026-01-31",1,5]})",
             .names = "{}",
             .expected = R"(null | `dateAdd` takes a date, a timestamp or ISO text, an int and a unit)"},
            {.expr = R"({"fn":"dateAdd","args":["2026-01-31",99999999,"years"]})",
             .names = "{}",
             .expected = R"(null | the date is out of range)"},
            {.expr = R"({"fn":"dateAdd","args":["9999-12-31",1,"days"]})",
             .names = "{}",
             .expected = R"(null | the date is out of range)"},
            {.expr = R"({"fn":"dateAdd","args":["0001-01-01",-1,"days"]})",
             .names = "{}",
             .expected = R"(null | the date is out of range)"},
            {.expr = R"({"fn":"dateAdd","args":["2026-01-31T10:00:00Z",90,"minutes"]})",
             .names = "{}",
             .expected = R"("2026-01-31T11:30:00.000Z")"},
            {.expr = R"({"fn":"dateAdd","args":["",1,"days"]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"coalesce","args":[null,null]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"engaged","args":["x"]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"engaged","args":[""]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"isEmpty","args":[{"lit":[]}]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"contains","args":["abc","b"]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"contains","args":[5,"b"]})",
             .names = "{}",
             .expected = R"(null | `contains` takes two strings)"},
            {.expr = R"({"fn":"lt","args":[1,"a"]})",
             .names = "{}",
             .expected = R"(null | the operands are not of one comparable kind)"},
            {.expr = R"({"fn":"lt","args":["a","b"]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"ge","args":[{"lit":{"num":1,"den":2,"dp":1}},0]})",
             .names = "{}",
             .expected = R"(true)"},
            {.expr = R"({"fn":"eq","args":[{"lit":[1]},{"lit":[1]}]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"and","args":[true,"x"]})",
             .names = "{}",
             .expected = R"(null | a logical operand is not a bool)"},
            {.expr = R"({"fn":"or","args":[false,null]})", .names = "{}", .expected = R"(null)"},
            {.expr = R"({"fn":"not","args":["x"]})", .names = "{}", .expected = R"(null | `not` takes a bool)"},
            {.expr = R"({"fn":"any","args":[{"lit":[false,true]}]})", .names = "{}", .expected = R"(true)"},
            {.expr = R"({"fn":"all","args":[{"lit":[true,1]}]})",
             .names = "{}",
             .expected = R"(null | an element is not a bool)"},
            {.expr = R"({"fn":"any","args":[5]})",
             .names = "{}",
             .expected = R"(null | the argument is not a list)"}}) {
        INFO(item.expr);
        CHECK(run(item.expr, item.names) == item.expected);
    }
}

TEST_CASE("cov expression: the spread of identical values is zero at every place up to the bound",
          "[ui][expr][cov][r3]") {
    // With no spread the result is 0 however many places are asked for, up to the bound of 18; one past it is refused
    // as for any sample. A sample with a spread still overflows where its true result does.
    std::vector<std::string> const samples = {"[3,3]", "[3,3,3,3]", "[-2,-2,-2]",
                                              R"([{"num":15,"den":10,"dp":1},{"num":15,"den":10,"dp":1}])"};
    for (std::string const function : {"stdev", "rsd"}) {
        for (std::string const& sample : samples) {
            auto const call = [&](int places) {
                std::string expr = R"({"fn":")";
                expr.append(function).append(R"(","args":[{"lit":)").append(sample).append("},");
                expr.append(std::to_string(places)).append("]}");
                return expr;
            };
            for (int const places : {0, 2, 16, 17, 18}) {
                CAPTURE(function, sample, places);
                CHECK(run(call(places)) == R"({"num":0,"den":1,"dp":)" + std::to_string(places) + "}");
            }
            CAPTURE(function, sample);
            CHECK(run(call(19)) == "null | the statistics take a list, places from 0 to 18 and a rounding mode");
        }
    }
    CHECK(run(R"({"fn":"rsd","args":[{"lit":[1,2]},18]})") == "null | the statistics overflow");
    CHECK(run(R"({"fn":"rsd","args":[{"lit":[0,0]},18]})") == "null | the RSD of values whose mean is zero");
}

// Mutation: drop RWF from the currencies without minor digits -> "1234.00 RWF".
TEST_CASE("cov expression: money shows no decimals for every currency ISO 4217 gives none", "[ui][expr][cov]") {
    for (std::string_view const code : {"BIF", "DJF", "GNF", "KMF", "RWF", "VUV", "XPF", "JPY"}) {
        std::string const expr = R"({"fn":"money","args":[1234,")" + std::string{code} + R"(","code"]})";
        CHECK(run(expr) == "\"1234 " + std::string{code} + "\"");
    }
    CHECK(run(R"({"fn":"money","args":[1234,"EUR","code"]})") == R"("1234.00 EUR")");
}

// Mutation: report a non-bool operand of `and` without counting it as a failure -> the element is grouped under a
// `null` key.
TEST_CASE("cov expression: a runs whose by fails inside and yields null", "[ui][expr][cov]") {
    CHECK(run(R"({"runs":{"lit":[{"a":5}]},"as":"x","by":{"fn":"and","args":[{"ref":"x.a"},true]}})") ==
          "null | a logical operand is not a bool");
    // The same failure in an operand of `add` fails the form the same way.
    CHECK(run(R"({"runs":{"lit":[{"a":"t"}]},"as":"x","by":{"fn":"add","args":[{"ref":"x.a"},1]}})") ==
          "null | an arithmetic operand is not a number");
}

// Mutation: cut the ISO text at fixed places -> "10000-01-0 T00:3".
TEST_CASE("cov expression: an instant the display zone moves past year 9999 is out of range, not cut text",
          "[ui][expr][cov]") {
    ui::StaticEnvironment env;
    env.format.utcOffsetMinutes = 60;
    env.names.insert_or_assign("when", ui::Value{*morph::time::DateTime::fromIso8601("9999-12-31T23:30:00Z")});
    env.names.insert_or_assign("before", ui::Value{*morph::time::DateTime::fromIso8601("9999-12-31T22:30:00Z")});
    auto const show = [&env](std::string_view text) {
        auto const parsed = ui::parseExpression(*ui::parseJson(text));
        REQUIRE(parsed.has_value());
        return ui::evaluate(**parsed, env);
    };
    CHECK(show(R"({"fn":"dateTime","args":[{"ref":"when"}]})").isNull());
    CHECK(show(R"({"fn":"date","args":[{"ref":"when"}]})").isNull());
    REQUIRE_FALSE(env.diagnostics.empty());
    CHECK(env.diagnostics.back().reason == "the date is out of range");
    CHECK(show(R"({"fn":"dateTime","args":[{"ref":"before"}]})") == ui::Value{"9999-12-31 23:30"});
}
