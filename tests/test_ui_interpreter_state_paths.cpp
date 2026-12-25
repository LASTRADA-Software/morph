// SPDX-License-Identifier: Apache-2.0

// Writes to a part of a state entry, by its path, and one state shared by the layouts of a `switch`.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "ui_interpreter_support.hpp"

// NOLINTBEGIN(modernize-use-designated-initializers): tables of cases, one per line.

namespace {

using morph::ui::testing::Harness;

// What the entry `s`, starting as @p init, holds after `{"set": "s.<path>", "value": <value>}`, and how many
// diagnostics that write left.
struct Written {
    std::string value;
    std::size_t refusals = 0;
};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the three read differently at each call; a swap fails the case.
Written write(std::string_view init, std::string_view path, std::string_view value) {
    Harness h;
    auto const screen = h.mount(R"({"vocab":"ui/1","id":"paths","state":{"s":{"init":{"lit":)" + std::string{init} +
                                R"(}}},"view":{"kind":"button","testId":"go","label":"Go","onClick":{"set":"s.)" +
                                std::string{path} + R"(","value":{"lit":)" + std::string{value} + "}}}}");
    h.backend.click(h.byTestId("Button", "go"));
    h.settle();
    return {.value = morph::ui::testing::readJson(*screen, R"({"ref":"s"})"), .refusals = h.diagnostics.size()};
}

}  // namespace

// Mutations: `withPath` making a record under a number or a text, writing past a list's end, reading `1x` as 1, or
// dropping the fields beside the one written.
TEST_CASE("interpreter state: a write by path changes that part alone, and one with nowhere to go is refused",
          "[ui][interpreter][state]") {
    struct Case {
        std::string_view init;
        std::string_view path;
        std::string_view after;  // empty for a refused write, which leaves the entry as it was
    };
    for (Case const& one : {
             Case{R"({"a":1,"b":2})", "a", R"({"a":9,"b":2})"},
             Case{R"({"a":1})", "c", R"({"a":1,"c":9})"},
             Case{"null", "a", R"({"a":9})"},
             Case{"null", "a.b", R"({"a":{"b":9}})"},
             Case{R"({"a":{"b":1,"c":2}})", "a.c", R"({"a":{"b":1,"c":9}})"},
             Case{"[1,2]", "1", "[1,9]"},
             Case{R"([{"a":1},{"a":2}])", "0.a", R"([{"a":9},{"a":2}])"},
             Case{"[1,2]", "2", ""},
             Case{"[1,2]", "first", ""},
             Case{"[1,2]", "1x", ""},
             Case{"[1,2]", "1.a", ""},
             Case{R"({"a":1})", "a.b", ""},
             Case{R"({"a":"text"})", "a.b.c", ""},
             Case{"5", "a", ""},
         }) {
        CAPTURE(one.init, one.path);
        Written const written = write(one.init, one.path, "9");
        CHECK(written.value == (one.after.empty() ? one.init : one.after));
        CHECK(written.refusals == (one.after.empty() ? 1U : 0U));
    }
}

// Mutations: `sameExpr` or `sameElement` missing one member it compares, so two inputs over different things share a
// draft; or either taking equal nodes for different ones, so the draft is lost with the layout.
TEST_CASE("interpreter state: a case's input keeps the default layout's draft only while both are the same input",
          "[ui][interpreter][state]") {
    struct Case {
        std::string_view name;
        std::string_view inDefault;
        std::string_view inCase;
        bool shared;
    };
    for (Case const& one : {
             Case{"the same", "", "", true},
             Case{"laid out differently", R"(,"label":"A")", R"(,"label":"B")", true},
             Case{"the same name", R"(,"value":{"ref":"one"})", R"(,"value":{"ref":"one"})", true},
             Case{"the same call", R"(,"value":{"fn":"coalesce","args":[{"ref":"rec.a"},"a"]})",
                  R"(,"value":{"fn":"coalesce","args":[{"ref":"rec.a"},"a"]})", true},
             Case{"a value on one side", "", R"(,"value":{"lit":"x"})", false},
             Case{"two literals", R"(,"value":{"lit":"x"})", R"(,"value":{"lit":"y"})", false},
             Case{"two names", R"(,"value":{"ref":"one"})", R"(,"value":{"ref":"two"})", false},
             Case{"two paths", R"(,"value":{"ref":"rec.a"})", R"(,"value":{"ref":"rec.b"})", false},
             Case{"two functions", R"(,"value":{"fn":"coalesce","args":[{"ref":"one"},"a"]})",
                  R"(,"value":{"fn":"format","args":[{"ref":"one"},"a"]})", false},
             Case{"two arguments", R"(,"value":{"fn":"coalesce","args":[{"ref":"one"},"a"]})",
                  R"(,"value":{"fn":"coalesce","args":[{"ref":"one"},"b"]})", false},
         }) {
        INFO(one.name);
        Harness h;
        auto const input = [](std::string_view testId, std::string_view extra) {
            return R"({"kind":"textInput","id":"note","testId":")" + std::string{testId} + "\"" + std::string{extra} +
                   "}";
        };
        auto const screen = h.mount(
            R"({"vocab":"ui/1","id":"layouts","state":{"narrow":{"init":false},"one":{"init":{"lit":"1"}},)"
            R"("two":{"init":{"lit":"2"}},"rec":{"init":{"lit":{"a":"a","b":"b"}}}},)"
            R"("view":{"kind":"column","children":[{"kind":"switch","on":{"ref":"narrow"},"cases":[)"
            R"({"when":true,"children":[)" +
            input("inCase", one.inCase) + R"(]}],"default":[)" + input("inDefault", one.inDefault) +
            R"(]},{"kind":"button","testId":"turn","label":"Turn","onClick":{"set":"narrow","value":true}}]}})");
        h.backend.edit(h.byTestId("TextInput", "inDefault"), "typed");
        h.settle();
        h.backend.click(h.byTestId("Button", "turn"));
        h.settle();
        bool const kept = h.backend.prop(h.byTestId("TextInput", "inCase"), "text") == "typed";
        CHECK(kept == one.shared);
    }
}

// NOLINTEND(modernize-use-designated-initializers)
