// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/forms/blank_as.hpp>
#include <morph/forms/engine/typed_form.hpp>
#include <morph/forms/forms.hpp>
#include <morph/reactive/runtime.hpp>
#include <optional>
#include <string>

#include "test_support.hpp"

// NOLINTBEGIN(misc-use-internal-linkage)
struct FtSum {
    int a = 0;
    int b = 0;
    std::optional<std::string> note;

    // The action's own rule, which the schema cannot state: the form must not submit past it.
    [[nodiscard]] bool validate() const { return a < 100; }
};
struct FtSumResult {
    int sum = 0;
};
// The rule reads a member the action computes: only an action prepared as the dispatcher prepares it can pass.
struct FtOrder {
    std::optional<int> pieces;
    std::optional<int> price;
    std::optional<int> total;

    static constexpr auto computedFields =
        morph::forms::computeList(morph::forms::computed<&FtOrder::total, &FtOrder::pieces, &FtOrder::price>(
            [](auto const& order) { return order.pieces.value_or(0) * order.price.value_or(0); }));

    [[nodiscard]] bool validate() const { return total.has_value() && *total > 0; }
};
struct FtRemark {
    int id = 0;
    morph::forms::Blankable<std::string> remark;
};
struct FtModel {
    FtSumResult execute(FtSum const& action) { return FtSumResult{.sum = action.a + action.b}; }
    FtSumResult execute(FtOrder const& action) { return FtSumResult{.sum = action.total.value_or(-1)}; }
    FtSumResult execute(FtRemark const& action) { return FtSumResult{.sum = action.id}; }
};
// NOLINTEND(misc-use-internal-linkage)

BRIDGE_REGISTER_MODEL(FtModel, "Test_FormsEngineTyped_Model")
BRIDGE_REGISTER_ACTION(FtModel, FtSum, "Test_FormsEngineTyped_Sum")
BRIDGE_REGISTER_ACTION(FtModel, FtOrder, "Test_FormsEngineTyped_Order")
BRIDGE_REGISTER_ACTION(FtModel, FtRemark, "Test_FormsEngineTyped_Remark")

namespace {

struct TypedStack {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner{};
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), owner};
    morph::reactive::Runtime rt{owner};
    morph::bridge::BridgeHandler<FtModel> handler{bridge, &owner};
};

}  // namespace

TEST_CASE("Form<A>: the typed model is the runtime model of the same schema", "[forms-engine][typed]") {
    TypedStack stack;
    morph::forms::Form<FtSum, FtModel> form{stack.rt, stack.handler, morph::forms::ChoiceFetcher{}};
    auto const runtime =
        morph::forms::FormModel::fromSchema("Test_FormsEngineTyped_Sum", morph::forms::schemaJson<FtSum>());
    REQUIRE(runtime.has_value());
    auto const& typed = form.session().model();
    CHECK(typed.actionType() == "Test_FormsEngineTyped_Sum");
    REQUIRE(typed.fields().size() == runtime->fields().size());
    for (std::size_t i = 0; i < typed.fields().size(); ++i) {
        CHECK(typed.fields()[i].name == runtime->fields()[i].name);
        CHECK(typed.fields()[i].kind == runtime->fields()[i].kind);
        CHECK(typed.fields()[i].required == runtime->fields()[i].required);
    }
}

TEST_CASE("Form<A>: set<> is a typed, programmatic change; the next edit submits through the handler",
          "[forms-engine][typed]") {
    TypedStack stack;
    morph::forms::Form<FtSum, FtModel> form{stack.rt, stack.handler, morph::forms::ChoiceFetcher{}};
    form.set<&FtSum::a>(3);
    form.set<&FtSum::b>(4);
    REQUIRE(form.ready());
    CHECK(form.session().body() == R"({"a":3,"b":4})");
    REQUIRE(form.value().has_value());
    CHECK(form.value()->a == 3);
    CHECK_FALSE(form.lastResult().has_value());  // set<> never submits

    form.session().field("b").text().set("5");
    REQUIRE(morph::testing::pumpOwnerUntil(stack.owner, [&] { return form.lastResult().has_value(); }));
    CHECK(form.lastResult()->sum == 8);
    CHECK(form.session().lastReply() == R"({"sum":8})");
    CHECK(form.error() == nullptr);
}

TEST_CASE("Form<A>: the caller's own acceptance is asked before the action's", "[forms-engine][typed]") {
    TypedStack stack;
    bool accept = false;
    morph::forms::FormSessionOptions options{};
    options.accepts = [&accept](std::string_view) { return accept; };
    morph::forms::Form<FtSum, FtModel> form{stack.rt, stack.handler, morph::forms::ChoiceFetcher{},
                                            std::move(options)};
    form.set<&FtSum::a>(150);  // the action would refuse this too, but the caller is asked first
    form.set<&FtSum::b>(1);
    CHECK_FALSE(form.ready());
    accept = true;
    form.set<&FtSum::a>(99);
    CHECK(form.ready());
    form.set<&FtSum::a>(150);
    CHECK_FALSE(form.ready());  // accepted by the caller, refused by the action
}

TEST_CASE("Form<A>: the action's validate() joins readiness", "[forms-engine][typed]") {
    TypedStack stack;
    morph::forms::Form<FtSum, FtModel> form{stack.rt, stack.handler, morph::forms::ChoiceFetcher{}};
    form.set<&FtSum::a>(150);
    form.set<&FtSum::b>(1);
    CHECK(form.session().field("a").error().get() == std::nullopt);  // every field encodes...
    CHECK_FALSE(form.ready());                                       // ...but the action refuses
    CHECK_FALSE(form.session().body().has_value());
    form.set<&FtSum::a>(99);
    CHECK(form.ready());
    form.set<&FtSum::note>(std::string{"why"});
    CHECK(form.session().body() == R"({"a":99,"b":1,"note":"why"})");
}

// Mutation: reading `ActionValidator<A>::ready` on the decoded body alone leaves the form unready for ever, because
// the body holds no computed member.
TEST_CASE("Form<A>: a rule over a computed member is judged on the action as the dispatcher prepares it",
          "[forms-engine][typed]") {
    TypedStack stack;
    morph::forms::Form<FtOrder, FtModel> form{stack.rt, stack.handler, morph::forms::ChoiceFetcher{}};
    form.set<&FtOrder::pieces>(3);
    form.set<&FtOrder::price>(0);
    CHECK_FALSE(form.ready());  // the total is 0, which the rule refuses
    form.set<&FtOrder::price>(5);
    CHECK(form.ready());
    form.session().field("pieces").text().set("4");
    CHECK(form.session().body() == R"({"pieces":4,"price":5})");
    REQUIRE(morph::testing::pumpOwnerUntil(stack.owner, [&] { return form.lastResult().has_value(); }));
    CHECK(form.lastResult()->sum == 20);
}

// Mutation: writing an absent `Blankable` as its own JSON gives `null`, which the field reads as cleared.
TEST_CASE("Form<A>: set<> with an absent Blankable leaves the member out", "[forms-engine][typed]") {
    TypedStack stack;
    morph::forms::Form<FtRemark, FtModel> form{stack.rt, stack.handler, morph::forms::ChoiceFetcher{}};
    form.set<&FtRemark::id>(7);
    FtRemark const prepared{.id = 7, .remark = {}};
    form.set<&FtRemark::remark>(prepared.remark);
    CHECK(form.session().body() == R"({"id":7})");
    REQUIRE(form.value().has_value());
    CHECK_FALSE(form.value()->remark.cleared());
}
