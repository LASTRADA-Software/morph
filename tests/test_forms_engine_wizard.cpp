// SPDX-License-Identifier: Apache-2.0
//
// Wizards, headless: WizardSession's steps, and the rules spec 2 adds for returning to a step and resubmitting a
// changed one. Back and Next drawn as buttons, and the chrome, are test_forms_engine_wizard_view.cpp's.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/forms/engine/form_session.hpp>
#include <morph/forms/engine/wizard.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "forms_engine_support.hpp"

namespace {

using morph::forms::WizardModel;
using morph::forms::WizardSession;
using morph::test::formsengine::Call;
using morph::test::formsengine::Harness;

// The fixture wizard and its schemas.
constexpr std::string_view kWizard = R"({"w-title":"Test flow","w-steps":[
  {"action":"WizStepOne","title":"One"},
  {"action":"WizStepTwo","title":"Two","prefill":{"refId":"WizStepOne.id"}}]})";

[[nodiscard]] morph::forms::SchemaLookup schemas(bool explicitSecond = false) {
    return [explicitSecond](std::string_view action) -> std::optional<std::string> {
        if (action == "WizStepOne") {
            return R"({"properties":{"label":{"type":"string","x-order":0}},"required":["label"]})";
        }
        if (action == "WizStepTwo") {
            return explicitSecond
                       ? R"({"properties":{"refId":{"type":"integer","x-order":0},"note":{"type":"string","x-order":1}},)"
                         R"("required":["refId","note"],"x-submitMode":"explicit"})"
                       : R"({"properties":{"refId":{"type":"integer","x-order":0}},"required":["refId"]})";
        }
        return std::nullopt;
    };
}

[[nodiscard]] WizardModel wizardModel(std::string_view json = kWizard) {
    auto model = WizardModel::fromSchema("TestWizard", json);
    INFO((model ? std::string{} : model.error().path + ": " + model.error().message));
    REQUIRE(model.has_value());
    return *std::move(model);
}

/// Step one replies with the id it created, past 2^53 so it must travel exactly; step two with a summary.
[[nodiscard]] std::optional<std::string> wizardServer(Call const& call) {
    if (call.action == "WizStepOne") {
        return std::string{R"({"id":9007199254740993,"label":"x"})"};
    }
    return std::string{R"({"summary":"ok"})"};
}

struct Stack {
    Harness harness;
    std::unique_ptr<WizardSession> wizard;

    explicit Stack(bool explicitSecond = false,
                   morph::test::formsengine::FakeServer::Responder responder = wizardServer) {
        harness.server.replyWith(std::move(responder));
        wizard = std::make_unique<WizardSession>(harness.rt, wizardModel(), schemas(explicitSecond),
                                                 harness.server.submitter(), harness.server.fetcher());
        harness.settle();
    }

    [[nodiscard]] std::size_t count(std::string_view action) const {
        std::size_t total = 0;
        for (Call const& call : harness.server.submits()) {
            total += call.action == action ? 1U : 0U;
        }
        return total;
    }
};

}  // namespace

TEST_CASE("WizardModel: the w-* document reads into titled steps with their prefill", "[forms-engine][wizard]") {
    WizardModel const model = wizardModel();
    CHECK(model.id() == "TestWizard");
    CHECK(model.title() == "Test flow");
    REQUIRE(model.steps().size() == 2);
    CHECK(model.steps()[1].prefill == std::vector<std::pair<std::string, std::string>>{{"refId", "WizStepOne.id"}});
    CHECK(WizardModel::fromSchema("W", R"({"w-steps":{}})").error().path == "w-steps");
    CHECK(WizardModel::fromSchema("W", R"({"w-steps":[]})").error().path == "w-steps");
    CHECK(WizardModel::fromSchema("W", R"({"w-steps":[{"title":"x"}]})").error().path == "w-steps[0]");
    CHECK(WizardModel::fromSchema("W", R"({"w-steps":[{"action":"A","prefill":{"f":"nodot"}}]})").error().path ==
          "w-steps[0].prefill.f");
}

TEST_CASE("WizardSession: an unknown step schema is refused at construction", "[forms-engine][wizard]") {
    Harness harness;
    CHECK_THROWS_AS(WizardSession(harness.rt, wizardModel(), [](std::string_view) { return std::nullopt; },
                                  harness.server.submitter(), {}),
                    std::invalid_argument);
}

TEST_CASE("WizardSession: Next waits for the step's successful submission; Back always returns",
          "[forms-engine][wizard]") {
    Stack stack;
    CHECK(stack.wizard->current() == 0);
    CHECK_FALSE(stack.wizard->canNext());  // nothing typed, nothing replied
    CHECK_FALSE(stack.wizard->canBack());
    stack.harness.server.replyWith([](Call const&) { return std::optional<std::string>{}; });  // hold the reply
    stack.harness.type(stack.wizard->step(0), "label", "sample");
    REQUIRE(stack.count("WizStepOne") == 1);  // automatic mode submitted
    CHECK_FALSE(stack.wizard->stepDone(0));
    CHECK_FALSE(stack.wizard->canNext());  // the submission has not replied
    stack.wizard->next();
    CHECK(stack.wizard->current() == 0);

    stack.harness.server.resolveSubmit(0, R"({"id":1,"label":"sample"})");
    stack.harness.settle();
    CHECK(stack.wizard->stepDone(0));
    CHECK(stack.wizard->canNext());
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.wizard->current() == 1);
    CHECK(stack.wizard->onLastStep());
    CHECK_FALSE(stack.wizard->canNext());
    CHECK(stack.wizard->canBack());
    stack.wizard->back();
    CHECK(stack.wizard->current() == 0);
    CHECK(stack.wizard->step(0).field("label").text().peek() == "sample");  // kept
}

TEST_CASE("WizardSession: a failed submission leaves the step not done", "[forms-engine][wizard]") {
    Stack stack{false, [](Call const&) { return std::optional<std::string>{}; }};
    stack.harness.type(stack.wizard->step(0), "label", "sample");
    stack.harness.server.rejectSubmit(0, "refused");
    stack.harness.settle();
    CHECK_FALSE(stack.wizard->stepDone(0));
    CHECK(stack.wizard->step(0).lastError() != nullptr);
    CHECK(stack.wizard->canNext());  // ready again: Next resubmits
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.count("WizStepOne") == 2);
    CHECK(stack.wizard->current() == 0);  // waits for the resubmission
    stack.harness.server.resolveSubmit(1, R"({"id":1})");
    stack.harness.settle();
    CHECK(stack.wizard->current() == 1);  // and moves on once it succeeded
}

TEST_CASE("WizardSession: entering a step applies its prefill as JSON values, the reply winning",
          "[forms-engine][wizard]") {
    Stack stack;
    stack.harness.type(stack.wizard->step(0), "label", "sample");
    CHECK(stack.wizard->resolved("WizStepOne.label") == R"("x")");  // the reply's label beat the draft's
    CHECK(stack.wizard->resolved("WizStepOne.id") == "9007199254740993");
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    CHECK(stack.wizard->step(1).field("refId").text().peek() == "9007199254740993");
    // Prefilled ready in automatic mode: entering submitted it once, with the exact id.
    REQUIRE(stack.count("WizStepTwo") == 1);
    CHECK(stack.harness.server.lastBody() == R"({"refId":9007199254740993})");
}

TEST_CASE("WizardSession: returning to a done step submits nothing; Next resubmits only a changed body",
          "[forms-engine][wizard]") {
    Stack stack;
    stack.harness.type(stack.wizard->step(0), "label", "sample");
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    std::size_t const firstSteps = stack.count("WizStepOne");
    std::size_t const secondSteps = stack.count("WizStepTwo");

    stack.wizard->back();
    stack.harness.settle();
    stack.wizard->next();  // step one is done with this body: no resubmission
    stack.harness.settle();
    CHECK(stack.wizard->current() == 1);
    CHECK(stack.count("WizStepOne") == firstSteps);
    CHECK(stack.count("WizStepTwo") == secondSteps);  // step two is done too: entering it submits nothing

    stack.wizard->back();
    stack.harness.type(stack.wizard->step(0), "label", "changed");  // automatic mode resubmits the changed body
    CHECK(stack.count("WizStepOne") == firstSteps + 1);
    CHECK(stack.wizard->stepDone(0));
}

TEST_CASE("WizardSession: in explicit mode Next submits the ready step and moves on after it succeeds",
          "[forms-engine][wizard]") {
    Stack stack{true};
    stack.harness.type(stack.wizard->step(0), "label", "sample");
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    morph::forms::FormSession& second = stack.wizard->step(1);
    CHECK(second.field("refId").text().peek() == "9007199254740993");
    CHECK(stack.count("WizStepTwo") == 0);  // explicit: entering submits nothing
    stack.harness.type(second, "note", "n");
    CHECK(stack.count("WizStepTwo") == 0);
    CHECK_FALSE(stack.wizard->canNext());  // the last step has no Next
    second.submit();
    stack.harness.settle();
    CHECK(stack.count("WizStepTwo") == 1);
    CHECK(stack.wizard->stepDone(1));
    // Done means "this body succeeded": an edit makes the step not done until the new body does.
    stack.harness.type(second, "note", "changed");
    CHECK_FALSE(stack.wizard->stepDone(1));
    second.submit();
    stack.harness.settle();
    CHECK(stack.wizard->stepDone(1));
}

TEST_CASE("WizardSession: a failed submission undoes an earlier success, even for the body that succeeded",
          "[forms-engine][wizard]") {
    Stack stack{true, [](Call const& call) -> std::optional<std::string> {
                    if (call.action == "WizStepOne") {
                        return std::string{R"({"id":1})"};
                    }
                    if (call.body.contains(R"("note":"bad")")) {
                        return std::nullopt;  // refused by hand below
                    }
                    return std::string{"{}"};
                }};
    stack.harness.type(stack.wizard->step(0), "label", "x");
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    morph::forms::FormSession& second = stack.wizard->step(1);
    stack.harness.type(second, "note", "good");
    second.submit();
    stack.harness.settle();
    REQUIRE(stack.wizard->stepDone(1));
    stack.harness.type(second, "note", "bad");
    second.submit();
    stack.harness.settle();
    stack.harness.server.rejectSubmit(stack.harness.server.submits().size() - 1, "refused");
    stack.harness.settle();
    stack.harness.type(second, "note", "good");  // back to the body that once succeeded
    CHECK_FALSE(stack.wizard->stepDone(1));      // the server's last word on this step was a refusal
}

TEST_CASE("WizardSession: titles resolve through the translations", "[forms-engine][wizard]") {
    Harness harness;
    morph::forms::FormSessionOptions options{};
    options.translations = [](std::string_view key, std::string_view) -> std::optional<std::string> {
        if (key == "TestWizard.title") {
            return "Ablauf";
        }
        if (key == "TestWizard.step.1.title") {
            return "Zwei";
        }
        return std::nullopt;
    };
    WizardSession const wizard{harness.rt, wizardModel(), schemas(), harness.server.submitter(), {}, options};
    CHECK(wizard.title() == "Ablauf");
    CHECK(wizard.stepTitle(0) == "One");
    CHECK(wizard.stepTitle(1) == "Zwei");
}

TEST_CASE("WizardModel: a malformed wizard document names where", "[forms-engine][wizard]") {
    auto const where = [](std::string_view json) {
        auto const model = WizardModel::fromSchema("W", json);
        return model.has_value() ? std::string{"(read)"} : model.error().path;
    };
    CHECK(where("not json").empty());
    CHECK(where("[]").empty());
    CHECK(where(R"({"w-steps":{}})") == "w-steps");
    CHECK(where(R"({"w-steps":[{"action":"A","prefill":[]}]})") == "w-steps[0].prefill");
    CHECK(where(R"({"w-steps":[{"action":"A","prefill":{"x":5}}]})") == "w-steps[0].prefill.x");
    CHECK(where(R"({"w-steps":[{"action":"A","prefill":{"x":"nodot"}}]})") == "w-steps[0].prefill.x");
}

TEST_CASE("WizardSession: construction refuses a missing submitter or a step schema that does not read",
          "[forms-engine][wizard]") {
    Harness harness;
    CHECK_THROWS_AS(WizardSession(harness.rt, wizardModel(), schemas(), {}, {}), std::invalid_argument);
    auto const broken = [](std::string_view) -> std::optional<std::string> { return "not a schema"; };
    CHECK_THROWS_AS(WizardSession(harness.rt, wizardModel(), broken, harness.server.submitter(), {}),
                    std::invalid_argument);
    CHECK_THROWS_AS(WizardSession(harness.rt, wizardModel(), {}, harness.server.submitter(), {}),
                    std::invalid_argument);
}

TEST_CASE(
    "WizardSession: Back on the first step stays; an unknown resolved value is absent; a prefill with nothing "
    "resolved leaves the field blank",
    "[forms-engine][wizard]") {
    Stack stack{false, [](Call const& call) -> std::optional<std::string> {
                    if (call.action == "WizStepOne") {
                        return std::string{"[1]"};  // not an object: nothing resolved
                    }
                    return std::string{"{}"};
                }};
    stack.wizard->back();
    CHECK(stack.wizard->current() == 0);
    CHECK_FALSE(stack.wizard->resolved("WizStepOne.id").has_value());
    stack.harness.type(stack.wizard->step(0), "label", "x");
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.wizard->current() == 1);
    CHECK(stack.wizard->step(1).field("refId").text().get().empty());
}

TEST_CASE("WizardSession: a failed submission from Next stays on the step", "[forms-engine][wizard]") {
    Stack stack{true, [](Call const& call) -> std::optional<std::string> {
                    if (call.action == "WizStepOne") {
                        return std::string{R"({"id":1})"};
                    }
                    return std::nullopt;  // step two's submissions wait
                }};
    stack.harness.type(stack.wizard->step(0), "label", "x");
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    stack.harness.type(stack.wizard->step(1), "note", "n");
    stack.wizard->back();  // leave the step while nothing is in flight
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    stack.wizard->step(1).submit();
    stack.harness.settle();
    stack.harness.server.rejectSubmit(stack.harness.server.submits().size() - 1, "refused");
    stack.harness.settle();
    CHECK_FALSE(stack.wizard->stepDone(1));
    CHECK(stack.wizard->current() == 1);
}

TEST_CASE("WizardModel: a malformed second step is named by its own index", "[forms-engine][wizard]") {
    auto const model = WizardModel::fromSchema("W", R"({"w-steps":[{"action":"A"},{"title":"no action"}]})");
    REQUIRE_FALSE(model.has_value());
    CHECK(model.error().path == "w-steps[1]");
}

TEST_CASE("WizardSession: a step that failed after Next does not advance when it later succeeds",
          "[forms-engine][wizard]") {
    Harness harness;
    harness.server.replyWith([](Call const&) -> std::optional<std::string> { return std::nullopt; });
    auto const explicitFirst = [](std::string_view action) -> std::optional<std::string> {
        if (action == "StepA") {
            return R"({"properties":{"label":{"type":"string"}},"required":["label"],"x-submitMode":"explicit"})";
        }
        return R"({"properties":{"note":{"type":"string"}},"required":["note"],"x-submitMode":"explicit"})";
    };
    WizardSession wizard{harness.rt, wizardModel(R"({"w-steps":[{"action":"StepA"},{"action":"StepB"}]})"),
                         explicitFirst, harness.server.submitter(), harness.server.fetcher()};
    harness.settle();
    harness.type(wizard.step(0), "label", "x");
    wizard.next();
    harness.settle();
    harness.server.rejectSubmit(0, "refused");
    harness.settle();
    REQUIRE(wizard.current() == 0);
    wizard.step(0).submit();
    harness.settle();
    harness.server.resolveSubmit(1, R"({"ok":true})");
    harness.settle();
    CHECK(wizard.stepDone(0));
    CHECK(wizard.current() == 0);
}

// Mutation: take every resolved reply as a save -> a refused step is done, records `errors` and Next moves on.
TEST_CASE("WizardSession: a reply that refuses a field saved nothing, however the step was submitted",
          "[forms-engine][wizard]") {
    // Step one is refused while its label is "taken"; any other label saves.
    auto const server = [](Call const& call) -> std::optional<std::string> {
        if (call.action == "WizStepOne") {
            return call.body.contains(R"("label":"taken")") ? std::string{R"({"errors":{"label":"already taken"}})"}
                                                            : std::string{R"({"id":1})"};
        }
        return std::string{R"({"summary":"ok"})"};
    };
    enum class How : std::uint8_t { Automatic, NextOnExplicit, ResubmitDoneStep };
    How const how = GENERATE(How::Automatic, How::NextOnExplicit, How::ResubmitDoneStep);
    CAPTURE(static_cast<int>(how));
    Harness harness;
    harness.server.replyWith(server);
    auto const explicitFirst = [](std::string_view action) -> std::optional<std::string> {
        if (action == "WizStepOne") {
            return R"({"properties":{"label":{"type":"string","x-order":0}},"required":["label"],)"
                   R"("x-submitMode":"explicit"})";
        }
        return R"({"properties":{"refId":{"type":"integer","x-order":0}},"required":["refId"]})";
    };
    WizardSession wizard{harness.rt, wizardModel(),
                         how == How::NextOnExplicit ? morph::forms::SchemaLookup{explicitFirst} : schemas(),
                         harness.server.submitter(), harness.server.fetcher()};
    harness.settle();
    morph::forms::FormSession& first = wizard.step(0);
    if (how == How::ResubmitDoneStep) {
        harness.type(first, "label", "fine");
        REQUIRE(wizard.stepDone(0));
        REQUIRE(wizard.resolved("WizStepOne.id") == std::optional<std::string>{"1"});
    }
    harness.type(first, "label", "taken");
    if (how == How::NextOnExplicit) {
        wizard.next();
        harness.settle();
    }
    REQUIRE(harness.server.lastBody() == R"({"label":"taken"})");
    CHECK(first.refusal("label") == std::optional<std::string>{"already taken"});
    CHECK_FALSE(wizard.stepDone(0));
    CHECK_FALSE(wizard.resolved("WizStepOne.errors").has_value());
    CHECK(wizard.resolved("WizStepOne.label") ==
          (how == How::ResubmitDoneStep ? std::optional<std::string>{R"("fine")"} : std::nullopt));
    CHECK(wizard.current() == 0);
    wizard.next();
    harness.settle();
    CHECK(wizard.current() == 0);  // Next submits the refused body again, and it is refused again
    // A clean save of a changed body makes the step done, and Next moves on.
    harness.type(first, "label", "free");
    if (how == How::NextOnExplicit) {
        wizard.next();
    } else {
        REQUIRE(wizard.stepDone(0));
        wizard.next();
    }
    harness.settle();
    CHECK(wizard.current() == 1);
    CHECK(wizard.resolved("WizStepOne.label") == std::optional<std::string>{R"("free")"});
}

// Mutation: call the submitter directly in relay instead of through callHost -> an empty Completion leaves the step
// pending for ever, and a throw leaves Next armed so a later Submit moves the wizard on.
TEST_CASE("WizardSession: a submitter that throws or returns an empty Completion refuses the step",
          "[forms-engine][wizard]") {
    bool const empty = GENERATE(true, false);
    CAPTURE(empty);
    Harness harness;
    harness.server.replyWith(wizardServer);
    auto const explicitFirst = [](std::string_view action) -> std::optional<std::string> {
        if (action == "WizStepOne") {
            return R"({"properties":{"label":{"type":"string","x-order":0}},"required":["label"],)"
                   R"("x-submitMode":"explicit"})";
        }
        return R"({"properties":{"refId":{"type":"integer","x-order":0}},"required":["refId"]})";
    };
    int faults = 1;
    morph::forms::Submitter const inner = harness.server.submitter();
    morph::forms::Submitter const submitter =
        [&faults, empty, inner](std::string_view action, std::string body) -> morph::async::Completion<std::string> {
        if (faults > 0) {
            --faults;
            if (empty) {
                return {};
            }
            throw std::runtime_error{"channel closed"};
        }
        return inner(action, std::move(body));
    };
    WizardSession wizard{harness.rt, wizardModel(), morph::forms::SchemaLookup{explicitFirst}, submitter,
                         harness.server.fetcher()};
    harness.settle();
    harness.type(wizard.step(0), "label", "x");
    wizard.next();
    harness.settle();
    CHECK_FALSE(wizard.step(0).pending());
    CHECK_FALSE(wizard.stepDone(0));
    CHECK(wizard.current() == 0);
    // Next was disarmed by the failure: a plain Submit that saves does not move the wizard on.
    wizard.step(0).submit();
    harness.settle();
    CHECK(wizard.stepDone(0));
    CHECK(wizard.current() == 0);
}

// Mutation: add or replace only the members a success names -> the cleared quantity stays resolved, and the next
// step still shows and would send 5.
TEST_CASE("WizardSession: a member a later success of the same step leaves out is no longer resolved or prefilled",
          "[forms-engine][wizard]") {
    Harness harness;
    harness.server.replyWith([](Call const&) { return std::optional<std::string>{"{}"}; });
    auto model = WizardModel::fromSchema("OptWizard", R"({"w-steps":[
      {"action":"WizOptA","title":"A"},
      {"action":"WizOptB","title":"B","prefill":{"qty":"WizOptA.qty"}}]})");
    REQUIRE(model.has_value());
    morph::forms::SchemaLookup const lookup = [](std::string_view action) -> std::optional<std::string> {
        if (action == "WizOptA") {
            return R"({"properties":{"label":{"type":"string","x-order":0},"qty":{"type":"integer","x-order":1}},)"
                   R"("required":["label"]})";
        }
        if (action == "WizOptB") {
            return R"({"properties":{"qty":{"type":"integer","x-order":0},"note":{"type":"string","x-order":1}},)"
                   R"("required":["note"]})";
        }
        return std::nullopt;
    };
    WizardSession wizard{harness.rt, *std::move(model), lookup, harness.server.submitter(), harness.server.fetcher()};
    harness.settle();
    harness.type(wizard.step(0), "label", "x");
    harness.type(wizard.step(0), "qty", "5");
    CHECK(wizard.resolved("WizOptA.qty") == std::optional<std::string>{"5"});
    wizard.next();
    harness.settle();
    REQUIRE(wizard.current() == 1);
    CHECK(wizard.step(1).field("qty").text().peek() == "5");

    wizard.back();
    harness.settle();
    harness.type(wizard.step(0), "qty", "");
    CHECK(harness.server.lastBody() == R"({"label":"x"})");
    CHECK_FALSE(wizard.resolved("WizOptA.qty").has_value());
    CHECK(wizard.resolved("WizOptA.label") == std::optional<std::string>{R"("x")"});
    wizard.next();
    harness.settle();
    REQUIRE(wizard.current() == 1);
    CHECK(wizard.step(1).field("qty").text().peek().empty());
}

// Mutation: record the prefilled body as seen when entering the step submits it while its earlier save runs -> the
// refused submission is never retried and the server keeps {"refId":1}.
TEST_CASE("WizardSession: an automatic step entered again while its earlier save runs sends the new body after it",
          "[forms-engine][wizard]") {
    Stack stack{false, [](Call const& call) -> std::optional<std::string> {
                    if (call.action == "WizStepOne") {
                        return std::string{call.body.contains("first") ? R"({"id":1})" : R"({"id":2})"};
                    }
                    return std::nullopt;  // step two's reply is held
                }};
    stack.harness.type(stack.wizard->step(0), "label", "first");
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    REQUIRE(stack.count("WizStepTwo") == 1);
    CHECK(stack.harness.server.lastBody() == R"({"refId":1})");
    std::size_t const firstSave = stack.harness.server.submits().size() - 1;

    stack.wizard->back();
    stack.harness.settle();
    stack.harness.type(stack.wizard->step(0), "label", "second");
    REQUIRE(stack.wizard->resolved("WizStepOne.id") == std::optional<std::string>{"2"});
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->current() == 1);
    CHECK(stack.wizard->step(1).field("refId").text().peek() == "2");
    CHECK(stack.count("WizStepTwo") == 1);  // refused while the first is in flight

    stack.harness.server.resolveSubmit(firstSave, "{}");
    stack.harness.settle();
    REQUIRE(stack.count("WizStepTwo") == 2);
    CHECK(stack.harness.server.lastBody() == R"({"refId":2})");
}

// Mutation: assign every prefill on each entry (the 7 typed over the prefilled id is gone after Back and Next).
TEST_CASE("WizardSession: returning to a step keeps what was typed over its prefill while the prefill is the same",
          "[forms-engine][wizard]") {
    std::string id = "3";
    Stack stack{true, [&id](Call const& call) -> std::optional<std::string> {
                    return call.action == "WizStepOne" ? R"({"id":)" + id + "}" : std::string{"{}"};
                }};
    stack.harness.type(stack.wizard->step(0), "label", "sample");
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.wizard->step(1).field("refId").text().peek() == "3");
    stack.harness.type(stack.wizard->step(1), "refId", "7");
    stack.wizard->back();
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.wizard->step(1).field("refId").text().peek() == "7");
    // Another result is another prefill.
    stack.wizard->back();
    id = "4";
    stack.harness.type(stack.wizard->step(0), "label", "other");
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.wizard->step(1).field("refId").text().peek() == "4");
}

namespace {

struct TwoSteps {
    Harness harness;
    std::unique_ptr<WizardSession> wizard;

    TwoSteps(std::string_view document, std::string_view first, std::string_view second,
             morph::test::formsengine::FakeServer::Responder responder = wizardServer) {
        harness.server.replyWith(std::move(responder));
        wizard = std::make_unique<WizardSession>(
            harness.rt, wizardModel(document),
            [first = std::string{first}, second = std::string{second}, seen = std::make_shared<int>(0)](
                std::string_view) -> std::optional<std::string> { return (*seen)++ == 0 ? first : second; },
            harness.server.submitter(), harness.server.fetcher());
        harness.settle();
    }
};

constexpr std::string_view kLabelStep =
    R"({"properties":{"label":{"type":"string","x-order":0},"note":{"type":"string","x-order":1}},"required":["label"],)"
    R"("x-submitMode":"explicit"})";

}  // namespace

// Mutation: build a later step without holding it (it is sent, and asks for its options, as the screen opens).
TEST_CASE("WizardSession: a later step sends nothing and asks for nothing before it is reached",
          "[forms-engine][wizard]") {
    TwoSteps stack{
        R"({"w-title":"T","w-steps":[{"action":"One","title":"1"},{"action":"Two","title":"2"}]})", kLabelStep,
        R"({"properties":{"kind":{"type":["string","null"],"x-optionsAction":"ListKinds","x-optionValue":"id",)"
        R"("x-optionLabel":"name","x-order":0}},"required":[]})"};
    CHECK(stack.harness.server.submits().empty());
    CHECK(stack.harness.server.fetches().empty());
    stack.harness.type(stack.wizard->step(0), "label", "x");
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.wizard->current() == 1);
    CHECK(stack.harness.server.fetches().size() == 1);
    REQUIRE(stack.harness.server.submits().size() == 2);
    CHECK(stack.harness.server.submits()[1].action == "Two");
    // Back and on again: the options are asked again, since the first step may have made another record.
    stack.wizard->back();
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.harness.server.fetches().size() == 2);
}

// Mutation: move on whatever the step holds by the time the reply arrives.
TEST_CASE("WizardSession: Next stays on a step edited while it was being saved", "[forms-engine][wizard]") {
    TwoSteps stack{R"({"w-title":"T","w-steps":[{"action":"One","title":"1"},{"action":"Two","title":"2"}]})",
                   kLabelStep, kLabelStep, [](Call const&) { return std::nullopt; }};
    stack.harness.type(stack.wizard->step(0), "label", "x");
    stack.wizard->next();
    stack.harness.settle();
    stack.harness.type(stack.wizard->step(0), "label", "corrected");
    stack.harness.server.resolveSubmit(0, "{}");
    stack.harness.settle();
    CHECK(stack.wizard->current() == 0);
    stack.wizard->next();
    stack.harness.settle();
    REQUIRE(stack.harness.server.submits().size() == 2);
    stack.harness.server.resolveSubmit(1, "{}");
    stack.harness.settle();
    CHECK(stack.wizard->current() == 1);
}

// Mutation: split a prefill path at its first dot.
TEST_CASE("WizardSession: a prefill follows an action whose type has a dot", "[forms-engine][wizard]") {
    TwoSteps stack{R"({"w-title":"T","w-steps":[{"action":"lab.Save","title":"1"},
                      {"action":"lab","title":"2","prefill":{"note":"lab.Save.note"}}]})",
                   kLabelStep, kLabelStep, [](Call const&) { return std::optional<std::string>{"{}"}; }};
    stack.harness.type(stack.wizard->step(0), "label", "x");
    stack.harness.type(stack.wizard->step(0), "note", "old");
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.wizard->step(1).field("note").text().peek() == "old");
    stack.wizard->back();
    stack.harness.type(stack.wizard->step(0), "note", "");
    stack.wizard->next();
    stack.harness.settle();
    CHECK(stack.wizard->current() == 1);
    CHECK(stack.wizard->step(1).field("note").text().peek().empty());
}
