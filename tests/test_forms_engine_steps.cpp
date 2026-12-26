// SPDX-License-Identifier: Apache-2.0

// A form over records of every kind of field: what it loaded and nobody changed is what it sends, whatever was typed,
// added, removed and taken back in between.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <morph/forms/engine/form_session.hpp>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "forms_engine_support.hpp"

namespace {

using morph::forms::FieldKind;
using morph::forms::FieldState;
using morph::test::formsengine::Harness;

// The members every record, its object and each of its rows have.
constexpr std::string_view kMembers = R"(
    "whole":{"type":["integer","null"],"x-order":0},
    "ratio":{"type":["number","null"],"x-order":1,"x-displayDecimals":2},
    "sum":{"type":["object","null"],"x-order":2,"x-decimalPlaces":2},
    "mass":{"type":["object","null"],"x-order":3,"x-decimalPlaces":3,"ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"},
            "x-unitAlternatives":[{"id":"g","display":"g","decimals":1,"num":1,"den":1000}]},
    "at":{"type":["string","null"],"format":"date-time","x-order":4},
    "day":{"type":["string","null"],"format":"date","x-order":5},
    "words":{"type":["string","null"],"x-order":6},
    "list":{"type":["array","null"],"items":{"type":"number"},"x-order":7},
    "names":{"type":["array","null"],"items":{"type":"string"},"x-order":8},
    "fixed":{"type":["number","null"],"x-order":9,"x-readonly":true,"x-displayDecimals":1})";

std::string schema() {
    std::string const members{kMembers};
    return R"({"type":"object","x-submitMode":"explicit","properties":{)" + members +
           R"(,"obj":{"type":["object","null"],"x-order":10,"properties":{)" + members +
           R"(}},"rows":{"type":"array","x-order":11,"items":{"type":"object","properties":{)" + members + "}}}}}";
}

// The values a member is loaded with, spelled as a form writes them; the first of each is no value.
struct Loaded {
    std::string_view member;
    std::vector<std::string_view> values;
};

std::vector<Loaded> const& loadedValues() {
    static std::vector<Loaded> const kValues{
        {.member = "whole", .values = {"", "0", "-7", "9223372036854775807"}},
        {.member = "ratio", .values = {"", "1.50", "0.25", "3.00"}},
        {.member = "sum",
         .values = {"", R"({"num":350,"den":100,"dp":2})", R"({"num":1,"den":3,"dp":2})",
                    R"({"num":-500,"den":100,"dp":2})"}},
        {.member = "mass",
         .values = {"", R"({"num":1500,"den":1000,"dp":3})", R"({"num":1,"den":7,"dp":3})",
                    R"({"num":12345,"den":10000,"dp":3})"}},
        {.member = "at", .values = {"", R"("2026-07-05T14:30:00Z")", R"("2026-07-05T14:30:15.500Z")"}},
        {.member = "day", .values = {"", R"("2026-07-05")", R"("1999-12-31")"}},
        {.member = "words", .values = {"", R"("a, \"b\"")", R"("x")"}},
        {.member = "list", .values = {"", "[]", "[1.5,2]", "[0.125]"}},
        {.member = "names", .values = {"", "[]", R"(["a","b"])", R"(["a, b"])"}},
        {.member = "fixed", .values = {"", "2.5", "1.25"}}};
    return kValues;
}

// Every scalar of the form, by the path that finds it.
// NOLINTNEXTLINE(misc-no-recursion): the fields nest.
void collect(FieldState const& field, std::string const& path, std::vector<std::string>& out) {
    if (field.spec().kind == FieldKind::Object) {
        for (auto const& member : field.members()) {
            collect(*member, path + "." + member->spec().name, out);
        }
    } else if (field.spec().kind == FieldKind::ObjectArray) {
        for (auto const& row : field.rows()) {
            for (auto const& cell : row->fields()) {
                collect(*cell, std::format("{}#{}.{}", path, row->key(), cell->spec().name), out);
            }
        }
    } else {
        out.push_back(path);
    }
}

}  // namespace

// Mutation: in `FormSession::setFormat`, leave the recorded texts as they were. An instant typed over before the
// display zone changes then reverts to the old zone's text, which names another instant.
TEST_CASE("form steps: a record sends back what it was loaded with once every edit is taken back",
          "[forms-engine][session][gestures]") {
    std::uint32_t const seed = GENERATE(1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U);
    CAPTURE(seed);
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same steps on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    auto const members = [&] {
        std::string out;
        for (Loaded const& member : loadedValues()) {
            std::string_view const value = member.values.at(below(member.values.size()));
            if (!value.empty()) {
                out += std::format(R"({}"{}":{})", out.empty() ? "" : ",", member.member, value);
            }
        }
        return out;
    };
    auto const record = [&] {
        std::string const own = members();
        std::string const inner = members();
        std::string rows;
        for (std::size_t at = below(4); at > 0; --at) {
            rows += (rows.empty() ? "{" : ",{") + members() + "}";
        }
        std::string out = "{" + own;
        if (!inner.empty()) {
            out += (out.size() == 1 ? "" : ",") + (R"("obj":{)" + inner + "}");
        }
        return out + (out.size() == 1 ? "" : ",") + R"("rows":[)" + rows + "]}";
    };
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::nullopt; });
    auto const form = harness.session("Steps", schema());
    std::string held = record();
    form->prefill(held);
    harness.settle();
    std::string done = "load " + held + "\n";
    auto const scalars = [&] {
        std::vector<std::string> out;
        for (auto const& field : form->fields()) {
            collect(*field, field->spec().name, out);
        }
        return out;
    };
    auto const format = [&](bool comma) {
        form->setFormat({.decimalSeparator = comma ? "," : ".", .groupSeparator = {}}, {}, {}, comma ? 120 : 0);
        harness.settle();
    };
    auto const takeBack = [&] {
        for (std::string const& path : scalars()) {
            form->revert(path);
        }
        auto const& rows = form->field("rows").rows();
        std::vector<std::uint64_t> added;
        for (auto const& row : rows) {
            if (form->rowModified("rows", row->key())) {
                added.push_back(row->key());
            }
        }
        for (std::uint64_t const key : added) {
            form->revert(std::format("rows#{}", key));
        }
        // An amount's text is kept through a change of the format, so it is read in the one it was written in.
        format(false);
        harness.settle();
        CHECK_FALSE(form->edited());
    };
    CHECK(form->body().value_or("none") == held);
    CHECK_FALSE(form->edited());
    constexpr std::array<std::string_view, 12> kTexts{"",    "5",      "1.25", "-3",         "abc",   "2026-01-02",
                                                      "1;2", "1.5; 2", "a, b", "2026-13-45", "1e400", " 7 "};
    for (int step = 0; step < 120; ++step) {
        std::vector<std::string> const paths = scalars();
        std::string const& path = paths.at(below(paths.size()));
        switch (below(9)) {
            case 0:
            case 1:
            case 2: {
                std::string_view const text = kTexts.at(below(kTexts.size()));
                done += std::format("type {} into {}\n", text, path);
                harness.type(*form, path, text);
                break;
            }
            case 3:
                if (form->field(path).spec().units.size() > 1) {
                    std::size_t const unit = below(2);
                    done += std::format("unit {} of {}\n", unit, path);
                    form->field(path).switchUnit(unit);
                    harness.settle();
                }
                break;
            case 4: {
                done += "revert " + path + "\n";
                form->revert(path);
                harness.settle();
                // A member of a row added since the load stays modified.
                CHECK((!form->modified(path) || path.starts_with("rows#")));
                break;
            }
            case 5: {
                auto& rows = form->field("rows");
                std::size_t const at = below(rows.rows().size() + 1);
                done += std::format("insert at {}\n", at);
                static_cast<void>(rows.insertRow(at));
                harness.settle();
                break;
            }
            case 6: {
                // Taken out and put back at once: a removal nobody takes back changes the record.
                auto& rows = form->field("rows");
                if (!rows.rows().empty()) {
                    std::uint64_t const key = rows.rows().at(below(rows.rows().size()))->key();
                    done += std::format("remove and restore {}\n", key);
                    std::string const before = form->partialBody();
                    std::array const keys{key};
                    auto taken = rows.removeRows(keys);
                    harness.settle();
                    rows.restoreRows(std::move(taken));
                    harness.settle();
                    CHECK(form->partialBody() == before);
                }
                break;
            }
            case 7:
                if (below(4) == 0) {
                    bool const comma = below(2) == 0;
                    done += comma ? "comma\n" : "point\n";
                    format(comma);
                }
                break;
            default:
                if (below(3) == 0) {
                    takeBack();
                    INFO(done);
                    REQUIRE(form->body().value_or("none") == held);
                    if (below(2) == 0) {
                        held = record();
                        done = "load " + held + "\n";
                        form->prefill(held);
                        harness.settle();
                        REQUIRE(form->body().value_or("none") == held);
                    }
                }
                break;
        }
    }
    takeBack();
    INFO(done);
    CHECK(form->body().value_or("none") == held);
}
