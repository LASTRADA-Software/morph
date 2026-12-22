// SPDX-License-Identifier: Apache-2.0

// First, ahead of every header that brings view.hpp: GCC's -Wshadow reports value.hpp's enumerator `Type::Key` when
// view.hpp's `ui::Key` was declared before it.
// clang-format off
#include <morph/ui/value.hpp>
// clang-format on

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <morph/forms/engine/field_model.hpp>
#include <morph/forms/forms.hpp>
#include <morph/ui/document.hpp>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <testkit/screen_harness.hpp>
#include <variant>
#include <vector>

#include "gallery/gallery.hpp"
#include "gallery/screens.hpp"

using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;

namespace {

/// Every `kind` named in @p json, at any depth: the view's nodes and the components' fallbacks.
// NOLINTNEXTLINE(misc-no-recursion): one level per nesting of the document's JSON.
void collectKinds(morph::ui::Json const& json, std::set<std::string>& kinds) {
    if (auto const* const object = std::get_if<morph::ui::Json::object_t>(&json.data)) {
        for (auto const& [key, value] : *object) {
            if (auto const* const text = std::get_if<std::string>(&value.data); text != nullptr && key == "kind") {
                kinds.insert(*text);
            }
            collectKinds(value, kinds);
        }
    } else if (auto const* const array = std::get_if<morph::ui::Json::array_t>(&json.data)) {
        for (auto const& item : *array) {
            collectKinds(item, kinds);
        }
    }
}

/// Every field kind among @p fields and their members.
// NOLINTNEXTLINE(misc-no-recursion): one level per nested object.
void collectFields(std::span<morph::forms::FieldSpec const> fields, std::set<morph::forms::FieldKind>& kinds) {
    for (auto const& field : fields) {
        kinds.insert(field.kind);
        collectFields(field.children, kinds);
    }
}

/// The kind declared after @p kind, or @p kind for the last. A switch, so a kind added to the enum does not compile
/// here until it is listed, and is then looked for in the form.
morph::forms::FieldKind nextKind(morph::forms::FieldKind kind) {
    using enum morph::forms::FieldKind;
    switch (kind) {
        case Text:
            return Multiline;
        case Multiline:
            return Integer;
        case Integer:
            return Number;
        case Number:
            return Decimal;
        case Decimal:
            return Quantity;
        case Quantity:
            return Boolean;
        case Boolean:
            return Enum;
        case Enum:
            return Choice;
        case Choice:
            return DateTime;
        case DateTime:
            return Date;
        case Date:
            return EpochDateTime;
        case EpochDateTime:
            return EpochDate;
        case EpochDate:
            return Slider;
        case Slider:
            return Array;
        case Array:
            return Object;
        case Object:
            return ObjectArray;
        case ObjectArray:
        default:
            // `default:` only for -Wswitch-default; every kind is listed, so -Wswitch-enum still names this switch
            // when one is added.
            return kind;
    }
}

}  // namespace

TEST_CASE("gallery: the screens register, validated, and the bundle builds", "[gallery]") {
    auto const built = gallery::bundle();
    INFO((built ? std::string{} : built.error().message()));
    REQUIRE(built.has_value());
    REQUIRE((*built)->screens.size() == 2);
}

// Mutation: drop a node kind from the screen — the missing kind is named here.
TEST_CASE("gallery: uses every node kind of ui/1", "[gallery]") {
    auto emitted = gallery::homeScreen().write();
    REQUIRE(emitted.has_value());
    std::set<std::string> used;
    // The view, and the components' fallbacks; elsewhere `kind` names a customization point's kind.
    auto const& document = std::get<morph::ui::Json::object_t>(emitted->json.data);
    collectKinds(document.at("view"), used);
    collectKinds(document.at("components"), used);
    std::vector<std::string_view> const kinds = morph::ui::nodeKinds();
    for (std::string_view const kind : kinds) {
        INFO("kind " << kind);
        CHECK(used.contains(std::string{kind}));
    }
    for (std::string const& kind : used) {
        INFO("kind " << kind);
        CHECK(std::ranges::find(kinds, std::string_view{kind}) != kinds.end());
    }
}

// Mutation: drop a member from SubmitFields, or its widget — the missing kind is named here.
TEST_CASE("gallery: the form has every field kind and every group kind", "[gallery]") {
    auto const read =
        morph::forms::FormModel::fromSchema("Gallery_SubmitFields", morph::forms::schemaJson<gallery::SubmitFields>());
    REQUIRE(read.has_value());
    morph::forms::FormModel const& form = *read;
    std::set<morph::forms::FieldKind> kinds;
    collectFields(form.fields(), kinds);
    for (auto kind = morph::forms::FieldKind::Text;; kind = nextKind(kind)) {
        INFO("field kind " << morph::forms::fieldKindName(kind));
        CHECK(kinds.contains(kind));
        if (nextKind(kind) == kind) {
            break;
        }
    }
    std::set<morph::forms::GroupKind> groups;
    for (auto const& group : form.groups()) {
        groups.insert(group.kind);
    }
    CHECK(groups.contains(morph::forms::GroupKind::Section));
    CHECK(groups.contains(morph::forms::GroupKind::Tab));
    CHECK(groups.contains(morph::forms::GroupKind::Accordion));
}

TEST_CASE("gallery: the form-fields screen mounts, and its form is sent", "[gallery]") {
    RigMode const mode = GENERATE(RigMode::Local, RigMode::Simulated);
    INFO("mode " << morph::examples::testing::nameOf(mode));
    ScreenHarness harness{gallery::localApp(), std::string{gallery::kFieldsScreen}, mode};
    CHECK(harness.mounted() == std::vector<std::string>{std::string{gallery::kFieldsScreen}});
    harness.edit("field_text", "Ada");
    REQUIRE(harness.submitForm("fields"));
    CHECK(harness.waitForText("reply", "The form was sent"));
    for (std::string const& problem : harness.problems()) {
        UNSCOPED_INFO(problem);
    }
    CHECK(harness.problems().empty());
}

TEST_CASE("gallery: mounts without a problem, and its query's rows reach the screen", "[gallery]") {
    RigMode const mode = GENERATE(RigMode::Local, RigMode::Simulated);
    INFO("mode " << morph::examples::testing::nameOf(mode));
    ScreenHarness harness{gallery::localApp(), std::string{gallery::kHomeScreen}, mode};
    CHECK(harness.mounted() == std::vector<std::string>{std::string{gallery::kHomeScreen}});
    CHECK(harness.waitForText("count", "3 facts"));
    // The count and the rows are separate updates, so the row is waited for in its own right.
    CHECK(harness.waitFor([&harness] { return harness.backend().find("Text", "text", "Renderers").has_value(); }));
    CHECK(harness.problems().empty());
    for (std::string const& problem : harness.problems()) {
        UNSCOPED_INFO(problem);
    }
}

TEST_CASE("gallery: a click, an edit and a choice change what the screen shows", "[gallery]") {
    RigMode const mode = GENERATE(RigMode::Local, RigMode::Simulated);
    INFO("mode " << morph::examples::testing::nameOf(mode));
    ScreenHarness harness{gallery::localApp(), std::string{gallery::kHomeScreen}, mode};
    REQUIRE(harness.waitForText("clicks", "0 clicks"));
    harness.click("click");
    CHECK(harness.waitForText("clicks", "1 clicks"));
    harness.edit("name", "Ada");
    CHECK(harness.waitForText("greeting", "Hello, Ada"));
    CHECK(harness.waitForText("flavour-text", "A plain flavour"));
    harness.choose("flavour", "fancy");
    CHECK(harness.waitForText("flavour-text", "A fancy flavour"));
    CHECK(harness.problems().empty());
}
