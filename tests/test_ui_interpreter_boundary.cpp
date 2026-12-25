// SPDX-License-Identifier: Apache-2.0

// What a `boundary` waits for: the queries its children read, through a scope declared inside it, through lets inside
// and outside it, and not the names such a scope declares itself.

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "ui_interpreter_support.hpp"

// NOLINTBEGIN(modernize-use-designated-initializers): tables of cases, one per line.

namespace {

using morph::ui::testing::Harness;

// A screen with the queries `a` and `b` and the let `outer` over `a`, whose boundary holds @p child beside nothing.
std::string boundaryOf(std::string_view child) {
    return R"({"vocab":"ui/1","id":"waits","models":{"sample":{"type":"Lims_SampleModel"}},)"
           R"("queries":{"a":{"model":"sample","action":"Lims_ListResults"},)"
           R"("b":{"model":"sample","action":"Lims_GetLimits"}},)"
           R"("let":{"outer":{"fn":"count","args":[{"query":"a"}]}},)"
           R"("view":{"kind":"boundary","loading":[{"kind":"text","testId":"loading","text":"loading"}],"children":[)" +
           std::string{child} + "]}}";
}

// A one-row `forEach` with @p scope, whose row shows @p text.
std::string rowOf(std::string_view scope, std::string_view text) {
    return R"({"kind":"forEach","rows":{"lit":[{"id":1}]},"key":{"row":"id"},"scope":)" + std::string{scope} +
           R"(,"children":[{"kind":"text","testId":"shown","text":{"fn":"format","args":["{0}",)" + std::string{text} +
           "]}}]}";
}

bool loading(Harness const& h) { return h.backend.find("Text", "testId", "loading").has_value(); }

}  // namespace

// Mutation: `ownQueriesOf` not following a nested scope's let (the children show before `a` settles).
TEST_CASE("interpreter boundary: a let of a scope inside it is waited on through the query it reads",
          "[ui][interpreter][boundary]") {
    Harness h;
    auto const screen = h.mount(boundaryOf(rowOf(R"({"let":{"n":{"fn":"count","args":[{"query":"a"}]}}})",
                                                 R"({"fn":"add","args":[{"ref":"n"},{"ref":"n"}]})")));
    h.reply(h.dispatcher.last("Lims_GetLimits"), "{}");
    CHECK(loading(h));
    h.reply(h.dispatcher.last("Lims_ListResults"), "[1,2]");
    CHECK_FALSE(loading(h));
    CHECK(h.text("shown") == "4");
}

// Mutation: a let of the document found through a nested scope's let not followed, or `b` waited on without being
// read.
TEST_CASE("interpreter boundary: a nested let over a let of the document waits for that let's query alone",
          "[ui][interpreter][boundary]") {
    Harness h;
    auto const screen = h.mount(boundaryOf(rowOf(R"({"let":{"m":{"ref":"n"},"n":{"ref":"outer"}}})",
                                                 R"({"fn":"add","args":[{"ref":"m"},{"ref":"n"}]})")));
    CHECK(loading(h));
    h.reply(h.dispatcher.last("Lims_ListResults"), "[1]");
    CHECK_FALSE(loading(h));  // `b` is read by nothing inside, so its call may still be open
    CHECK(h.text("shown") == "2");
}

// Mutations: `ownNested` missing one of the declarations, so a name of the row's own scope is looked up in the
// document's and `b` or `a` is waited on; `ownQueries` leaving a scope on the list once its node is done.
TEST_CASE("interpreter boundary: a name its own scope declares is not the document's", "[ui][interpreter][boundary]") {
    struct Case {
        std::string_view name;
        std::string_view scope;
        std::string_view text;
        std::string_view shows;
    };
    for (Case const& one : {
             Case{"state", R"({"state":{"own":{"init":{"lit":5}}}})", R"({"ref":"own"})", "5"},
             Case{"mutation", R"({"mutations":{"own":{"model":"sample","action":"Lims_DeleteSample"}}})",
                  R"({"pending":"own"})", "false"},
             Case{"query", R"({"queries":{"own":{"model":"sample","action":"Lims_Info","when":{"lit":false}}}})",
                  R"({"pending":"own"})", "false"},
             Case{"let", R"({"let":{"own":{"lit":7}}})", R"({"ref":"own"})", "7"},
         }) {
        INFO(one.name);
        Harness h;
        auto const screen = h.mount(boundaryOf(rowOf(one.scope, one.text)));
        CHECK_FALSE(loading(h));  // nothing inside reads `a` or `b`, both still open
        CHECK(h.text("shown") == one.shows);
    }
}

// Mutation: the scope stack not popped after a node, so a later sibling's read is taken for the earlier scope's.
TEST_CASE("interpreter boundary: a scope ends with its node", "[ui][interpreter][boundary]") {
    Harness h;
    auto const screen = h.mount(
        boundaryOf(rowOf(R"({"state":{"own":{"init":{"lit":5}}}})", R"({"ref":"own"})") +
                   R"(,{"kind":"text","testId":"after","text":{"fn":"format","args":["{0}",{"ref":"outer"}]}})"));
    CHECK(loading(h));
    h.reply(h.dispatcher.last("Lims_ListResults"), "[1,2,3]");
    CHECK_FALSE(loading(h));
    CHECK(h.text("after") == "3");
}

// NOLINTEND(modernize-use-designated-initializers)
