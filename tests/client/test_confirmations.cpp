// SPDX-License-Identifier: Apache-2.0
//
// The client shell asks the person what an action asks, in the frame's dialog, and the call goes on with the answer.

// First, ahead of every header that brings view.hpp: GCC's -Wshadow reports value.hpp's enumerator `Type::Key` when
// view.hpp's `ui::Key` was declared before it.
// clang-format off
#include <morph/ui/value.hpp>
// clang-format on

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/core/confirmation.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/bundle.hpp>
#include <morph/ui/service.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <testkit/fake_app_context.hpp>
#include <testkit/wait.hpp>
#include <utility>

namespace shell_confirmation_test {

/// Asks what to do with a batch's samples before it removes the batch.
struct Remove {};
struct Removed {
    std::string how;
};
struct Batches {
    Removed execute(Remove const& /*action*/) {
        return {.how = morph::model::askUser({.id = "samples",
                                              .code = "stock.samples",
                                              .args = {},
                                              .answers = {"keep", "remove"},
                                              .suggested = "keep",
                                              .message = "the batch has samples"})};
    }
};

}  // namespace shell_confirmation_test

BRIDGE_REGISTER_MODEL(shell_confirmation_test::Batches, "Confirm_Batches")
BRIDGE_REGISTER_ACTION(shell_confirmation_test::Batches, shell_confirmation_test::Remove, "Confirm_Remove")

namespace {

namespace client = morph::client;
namespace ui = morph::ui;
using morph::examples::testing::FakeAppContext;
using morph::examples::testing::pumpUntil;

constexpr std::string_view kScreen = R"({
  "vocab": "ui/1", "id": "stock.batches",
  "models": { "batches": { "type": "Confirm_Batches" } },
  "mutations": { "remove": { "model": "batches", "action": "Confirm_Remove" } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "remove", "label": "Remove", "onClick": [ { "run": "remove" } ] },
    { "kind": "text", "testId": "how", "text": { "fn": "format", "args": [ "{0}", { "get": { "result": "remove" }, "path": "how" } ] } },
    { "kind": "text", "testId": "refused",
      "text": { "fn": "format", "args": [ "{0}", { "fn": "engaged", "args": [ { "refusal": "remove" } ] } ] } } ] } })";

std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> bundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "stock", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "stock.batches";
    entry.title = "Batches";
    if (auto added = served.addScreen(std::move(entry), std::string{kScreen}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

struct Rig {
    Rig() {
        std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
        source.open(context,
                    [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
        REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
        REQUIRE(opened->has_value());
        shell = client::mountShell(context, backend, std::move(*opened), source,
                                   client::ShellOptions{.startScreen = "stock.batches"});
        REQUIRE(pumpUntil(context.owner(), [this] { return backend.find("Button", "testId", "remove").has_value(); }));
    }
    ~Rig() {
        shell.reset();
        source.close();
    }
    Rig(Rig const&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig&&) = delete;

    /// Clicks the button that runs the action, and waits for its question.
    void removeAsks() {
        backend.click(*backend.find("Button", "testId", "remove"));
        REQUIRE(pumpUntil(context.owner(), [this] { return open(); }));
    }
    [[nodiscard]] bool open() const {
        auto const dialog = backend.find("Dialog", "testId", "shell_confirm");
        return dialog && backend.prop(*dialog, "open") == "true";
    }
    [[nodiscard]] std::string text(std::string_view testId) const {
        auto const id = backend.find("Text", "testId", testId);
        return id ? backend.prop(*id, "text") : std::string{};
    }

    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "stock", .bundle = &bundle, .setUp = {}},
                               client::LocalSetup{}};
    std::unique_ptr<ui::MountedShell> shell;
};

}  // namespace

// Mutation: drop the shell's setAsker (no dialog opens, and the mutation is refused at once).
TEST_CASE("Client shell: an action's question opens a dialog, and the call goes on with the answer",
          "[client][shell][confirmation]") {
    Rig rig;
    rig.removeAsks();
    // A button for each answer, and one that gives none.
    auto const keep = rig.backend.find("Button", "testId", "shell_confirm_keep");
    REQUIRE(keep.has_value());
    CHECK(rig.backend.prop(*keep, "label") == "keep");
    REQUIRE(rig.backend.find("Button", "testId", "shell_confirm_cancel").has_value());

    rig.backend.click(*rig.backend.find("Button", "testId", "shell_confirm_remove"));
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] { return rig.text("how").contains("remove"); }));
    CHECK_FALSE(rig.open());
    CHECK(rig.text("refused") == "false");
}

TEST_CASE("Client shell: cancelling an action's question refuses the call, and the next one asks again",
          "[client][shell][confirmation]") {
    Rig rig;
    rig.removeAsks();
    rig.backend.click(*rig.backend.find("Button", "testId", "shell_confirm_cancel"));
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] { return rig.text("refused") == "true"; }));
    CHECK_FALSE(rig.open());
    rig.removeAsks();
}

TEST_CASE("Client shell: a shell that goes while an action asks sends nothing more", "[client][shell][confirmation]") {
    Rig rig;
    rig.removeAsks();
    rig.shell.reset();
    rig.context.owner().runFor(std::chrono::milliseconds{20});
    CHECK_FALSE(rig.open());
}
