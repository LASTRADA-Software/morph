// SPDX-License-Identifier: Apache-2.0
//
// The client shell's own part in what a screen shows: the width class it copies from its view backend into the
// session's `env`, and the top bar's head line it shows while the active tab's head has content.

// First, ahead of every header that brings view.hpp: GCC's -Wshadow reports value.hpp's enumerator `Type::Key` when
// view.hpp's `ui::Key` was declared before it.
// clang-format off
#include <morph/ui/value.hpp>
// clang-format on

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/core/backend.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/bundle.hpp>
#include <morph/ui/chat/protocol.hpp>
#include <morph/ui/service.hpp>
#include <morph/ui/shell_parts.hpp>
#include <morph/ui/shell_parts_view.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/tour_registry.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <testkit/fake_app_context.hpp>
#include <testkit/wait.hpp>
#include <tuple>
#include <utility>
#include <vector>

#include "probe_app.hpp"
#include "tours_app.hpp"

namespace client = morph::client;
namespace ui = morph::ui;
using morph::examples::testing::FakeAppContext;
using morph::examples::testing::pumpUntil;

namespace {

/// A public screen that shows the width class it reads.
constexpr std::string_view kWidthScreen = R"({
  "vocab": "ui/1", "id": "probe.width",
  "view": { "kind": "text", "testId": "width",
            "text": { "fn": "coalesce", "args": [ { "env": "widthClass" }, "" ] } } })";

/// The same, for the height class and the pointer.
constexpr std::string_view kSurfaceScreen = R"({
  "vocab": "ui/1", "id": "probe.width",
  "view": { "kind": "text", "testId": "width",
            "text": { "fn": "concat", "args": [ { "fn": "coalesce", "args": [ { "env": "heightClass" }, "-" ] }, " ",
                                                { "fn": "coalesce", "args": [ { "env": "pointer" }, "-" ] } ] } } })";

/// The bundle of one public screen.
/// @param text The screen.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> oneScreenBundle(std::string_view text) {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "probe.width";
    entry.isPublic = true;
    if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// The bundle of the screen that shows the width class.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> widthBundle() {
    return oneScreenBundle(kWidthScreen);
}

/// The bundle of the screen that shows the height class and the pointer.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> surfaceBundle() {
    return oneScreenBundle(kSurfaceScreen);
}

/// A screen with a head action, and one without a head.
constexpr std::string_view kHeaded = R"({
  "vocab": "ui/1", "id": "probe.headed",
  "actions": [ { "id": "refresh", "label": "Refresh", "onClick": [] } ],
  "view": { "kind": "text", "testId": "headed", "text": "headed" } })";
constexpr std::string_view kPlain = R"({
  "vocab": "ui/1", "id": "probe.plain",
  "view": { "kind": "text", "testId": "plain", "text": "plain" } })";

/// The bundle of those two screens, neither public, so the shell starts signed in with its navigator.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> headBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.headed", kHeaded}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

/// A screen whose lead sits inline beside the title, and an app document that puts the principal in the head.
constexpr std::string_view kInline = R"({
  "vocab": "ui/1", "id": "probe.inline", "leadPlacement": "inline", "subtitle": "Sub",
  "view": { "kind": "text", "testId": "inline", "text": "inline" } })";
constexpr std::string_view kHeadPrincipalApp = R"({"vocab":"ui/1","id":"app","principalPlacement":"head"})";

/// The inline screen and the plain one, with the app document, neither public.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> placementBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.inline", kInline}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    if (auto added = served.addFile(
            ui::BundleFile{.kind = "app", .id = "app", .bytes = std::string{kHeadPrincipalApp}, .isPublic = true});
        !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// A screen whose head asks for the headline role for its title.
constexpr std::string_view kHeadline = R"({
  "vocab": "ui/1", "id": "probe.headline", "title": "Instrument", "titleRole": "headline",
  "view": { "kind": "text", "testId": "headline", "text": "headline" } })";

/// The headline screen and the plain one, neither public.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> headlineBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.headline", kHeadline}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

/// A screen that asks for the white page surface.
constexpr std::string_view kPlainPage = R"({
  "vocab": "ui/1", "id": "probe.plainpage", "pageSurface": "plainPage",
  "view": { "kind": "text", "testId": "plainpage", "text": "plainpage" } })";

/// The plain-page screen and the plain one, neither public.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> pageSurfaceBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.plainpage", kPlainPage}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

/// A screen that asks the callee for an answer, in a dialog or as a tab, and shows what it got.
constexpr std::string_view kAsker = R"({
  "vocab": "ui/1", "id": "probe.asker", "title": "Asker",
  "state": { "got": { "init": "none" } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "got", "text": { "ref": "got" } },
    { "kind": "button", "testId": "askDialog", "label": "ask in a dialog",
      "onClick": { "navigate": "probe.callee", "as": "dialog",
                   "onResult": [ { "set": "got", "value": { "ref": "event" } } ],
                   "onCancel": [ { "set": "got", "value": "cancelled" } ] } },
    { "kind": "button", "testId": "askTab", "label": "ask in a tab",
      "onClick": { "navigate": "probe.callee",
                   "onResult": [ { "set": "got", "value": { "ref": "event" } } ],
                   "onCancel": [ { "set": "got", "value": "cancelled" } ] } } ] } })";

/// The callee, a singleton: it answers `yes`.
constexpr std::string_view kCallee = R"({
  "vocab": "ui/1", "id": "probe.callee", "title": "Callee",
  "view": { "kind": "button", "testId": "answer", "label": "answer", "onClick": [ { "return": "yes" } ] } })";

/// The bundle of the asker and the callee, neither public.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> callBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.asker", kAsker}, std::pair{"probe.callee", kCallee}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        entry.singleton = screenId == std::string_view{"probe.callee"};
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

/// An app document that counts `n` on the plain screen's entry while it is not 0.
constexpr std::string_view kCountingApp =
    R"({"vocab":"ui/1","id":"app","state":{"n":{"init":3}},"navigation":[)"
    R"({"screen":"probe.plain","text":{"fn":"format","args":["{0}",{"ref":"n"}]},"tone":"info",)"
    R"("visible":{"fn":"ne","args":[{"ref":"n"},0]}}]})";

/// A screen that sets the app document's `n`.
constexpr std::string_view kCounter = R"({
  "vocab": "ui/1", "id": "probe.counter",
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "five", "label": "five", "onClick": { "set": "app.n", "value": 5 } },
    { "kind": "button", "testId": "none", "label": "none", "onClick": { "set": "app.n", "value": 0 } } ] } })";

/// The counter, the plain screen and the counting app document, no screen public.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> countingBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.counter", kCounter}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    if (auto added = served.addFile(
            ui::BundleFile{.kind = "app", .id = "app", .bytes = std::string{kCountingApp}, .isPublic = true});
        !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// A screen whose title is runs that follow its state: a plate ID in the mono face, renamed by a button.
constexpr std::string_view kTitled = R"({
  "vocab": "ui/1", "id": "probe.titled", "title": "Plate PL-0193",
  "titleSpans": { "list": [ "Plate ", { "obj": { "text": { "ref": "plate" }, "mono": true } } ] },
  "state": { "plate": { "init": "PL-0193" } },
  "view": { "kind": "button", "testId": "rename", "label": "rename",
            "onClick": [ { "set": "plate", "value": "PL-0200" } ] } })";

/// The bundle of that one screen, not public, so the shell starts signed in.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> titledBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "probe.titled";
    entry.title = "probe.titled";
    if (auto added = served.addScreen(std::move(entry), std::string{kTitled}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// A screen with an eyebrow above its title.
constexpr std::string_view kEyebrowed = R"({
  "vocab": "ui/1", "id": "probe.eyebrowed", "title": "Results",
  "eyebrow": "Step 2 of 4",
  "view": { "kind": "text", "testId": "eyebrowed", "text": "eyebrowed" } })";

/// The bundle of that one screen, not public, so the shell starts signed in.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> eyebrowBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "probe.eyebrowed";
    entry.title = "probe.eyebrowed";
    if (auto added = served.addScreen(std::move(entry), std::string{kEyebrowed}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// A screen whose root lays itself at the page's edges, and the plain screen.
constexpr std::string_view kEdgeScreen = R"({
  "vocab": "ui/1", "id": "probe.edge",
  "view": { "kind": "column", "pageEdge": true, "children": [
    { "kind": "text", "testId": "edge", "text": "edge" } ] } })";

/// The bundle of those two screens, neither public, so the shell starts signed in with its navigator.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> edgeBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.edge", kEdgeScreen}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

/// A widget's property, or nothing while no widget of that kind has that test id.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): a kind, a test id and a property name, as the backend reads them.
std::optional<std::string> propOf(ui::testing::RecordingBackend const& backend, std::string_view kind,
                                  std::string_view testId, std::string_view name) {
    auto const widget = backend.find(kind, "testId", testId);
    if (!widget) {
        return std::nullopt;
    }
    return backend.prop(*widget, name);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

/// The workspace's tab captions, as its bar shows them.
std::string tabCaptions(ui::testing::RecordingBackend const& backend) {
    std::vector<int> const bars = backend.all("Tabs");
    return bars.empty() ? std::string{} : backend.prop(bars.front(), "tabs");
}

/// The text the screen's `width` text shows, or nothing before it is mounted.
std::optional<std::string> shownWidth(ui::testing::RecordingBackend const& backend) {
    auto const text = backend.find("Text", "testId", "width");
    if (!text) {
        return std::nullopt;
    }
    return backend.prop(*text, "text");
}

/// A public screen that shows the `env` values the shell writes besides the width class.
constexpr std::string_view kEnvScreen = R"({
  "vocab": "ui/1", "id": "probe.env",
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "locale", "text": { "fn": "coalesce", "args": [ { "env": "locale" }, "null" ] } },
    { "kind": "text", "testId": "platform", "text": { "fn": "coalesce", "args": [ { "env": "platform" }, "null" ] } },
    { "kind": "text", "testId": "backend", "text": { "fn": "coalesce", "args": [ { "env": "backend" }, "null" ] } },
    { "kind": "text", "testId": "online", "text": { "if": [ { "env": "online" }, "on", "off" ] } } ] } })";

/// The bundle of that one screen.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> envBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "probe.env";
    entry.isPublic = true;
    if (auto added = served.addScreen(std::move(entry), std::string{kEnvScreen}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// A local backend whose connect and disconnect hooks the test fires, as a transport does.
class HookedBackend final : public morph::backend::LocalBackend {
public:
    using LocalBackend::LocalBackend;
    void setConnectHandler(std::function<void()> const& handler) override { *connect = handler; }
    void setDisconnectHandler(std::function<void()> const& handler) override { *disconnect = handler; }
    std::shared_ptr<std::function<void()>> connect = std::make_shared<std::function<void()>>();
    std::shared_ptr<std::function<void()>> disconnect = std::make_shared<std::function<void()>>();
    // Delivers an event as a server would; valid while the backend lives.
    std::shared_ptr<std::function<void(morph::wire::EventBody)>> emit =
        std::make_shared<std::function<void(morph::wire::EventBody)>>(
            [this](morph::wire::EventBody event) { deliverEvent(std::move(event)); });
};

/// A `changes` event naming the whole record @p record.
morph::wire::EventBody changesOf(std::string_view record) {
    return morph::wire::EventBody{
        .topic = std::string{morph::wire::kChangesTopic},
        .payload = glz::raw_json{R"({"records":[{"record":")" + std::string{record} + R"("}],"instances":[]})"}};
}

/// The env screen's application behind a transport the test can drop and restore.
class DroppingSource final : public client::Source {
public:
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the test fires these.
    std::shared_ptr<std::function<void()>> connectHook;
    std::shared_ptr<std::function<void()>> disconnectHook;
    std::shared_ptr<std::function<void(morph::wire::EventBody)>> emitHook;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

    /// @param bundle Builds the application's bundle; by default the env screen's.
    /// @param models The application's own dispatcher and registry; by default the process's.
    explicit DroppingSource(
        std::function<std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal>()> bundle = &envBundle,
        tours::Models models = {})
        : _bundle{std::move(bundle)}, _models{std::move(models)} {}
    ~DroppingSource() override { close(); }
    DroppingSource(DroppingSource const&) = delete;
    DroppingSource& operator=(DroppingSource const&) = delete;
    DroppingSource(DroppingSource&&) = delete;
    DroppingSource& operator=(DroppingSource&&) = delete;

    /// @return `remote`, as a source over a network transport is.
    [[nodiscard]] std::string backendName() const override { return "remote"; }

protected:
    [[nodiscard]] std::expected<Transport, ui::ConnectError> connect(ui::AppContext& /*context*/) override {
        auto served = _bundle();
        REQUIRE(served.has_value());
        _service = std::make_shared<ui::UiService>(
            std::move(*served), _models.dispatcher ? *_models.dispatcher : morph::model::detail::defaultDispatcher());
        _workers = std::make_unique<morph::exec::ThreadPoolExecutor>(1);
        auto made = std::make_unique<HookedBackend>(*_workers);
        connectHook = made->connect;
        disconnectHook = made->disconnect;
        emitHook = made->emit;
        return Transport{
            .backend = std::move(made),
            .exchange =
                [this](morph::wire::Envelope const& request, std::function<void(ui::ExchangeReply)> const& done) {
                    done(morph::wire::decode(_service->handle(request, *morph::session::allowAllAuthorizer())));
                },
            .serverEvents = false,
            .dispatcher = _models.dispatcher,
            .registry = _models.registry};
    }
    void disconnect() override {
        _workers.reset();
        _service.reset();
    }

private:
    std::function<std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal>()> _bundle;
    tours::Models _models;
    std::shared_ptr<ui::UiService> _service;
    std::unique_ptr<morph::exec::ThreadPoolExecutor> _workers;
};

/// A second screen, so a shell has two tabs to switch between.
constexpr std::string_view kOtherScreen = R"({
  "vocab": "ui/1", "id": "probe.other",
  "view": { "kind": "text", "testId": "other", "text": "Other" } })";

/// The env screen as one a signed-in person opens, so the frame shows its chrome.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> signedInBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "probe.env";
    if (auto added = served.addScreen(std::move(entry), std::string{kEnvScreen}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    ui::CatalogEntry other;
    other.id = "probe.other";
    other.title = "Other";
    if (auto added = served.addScreen(std::move(other), std::string{kOtherScreen}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// The env screen's application, with chat kinds answered by the test: `chatOffered` says whether the probe finds a
/// chat, and an end of chat waits for the test unless the exchange is failing.
class ChatSource final : public client::Source {
public:
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the test reads and sets these.
    bool chatOffered = true;
    bool failing = false;
    std::vector<std::string> kinds;
    std::vector<morph::wire::Envelope> turns;
    std::function<void(ui::ExchangeReply)> pendingEnd;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

    /// @param bundle Builds the application's bundle; by default the signed-in env screen's.
    explicit ChatSource(
        std::function<std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal>()> bundle = &signedInBundle)
        : _bundle{std::move(bundle)} {}
    ~ChatSource() override { close(); }

    /// Makes the server answer from @p bundle from now on, as a redeploy does.
    /// @param bundle The new bundle.
    void redeploy(std::shared_ptr<ui::ServedBundle const> bundle) {
        _service = std::make_shared<ui::UiService>(std::move(bundle), morph::model::detail::defaultDispatcher());
    }
    ChatSource(ChatSource const&) = delete;
    ChatSource& operator=(ChatSource const&) = delete;
    ChatSource(ChatSource&&) = delete;
    ChatSource& operator=(ChatSource&&) = delete;

protected:
    [[nodiscard]] std::expected<Transport, ui::ConnectError> connect(ui::AppContext& /*context*/) override {
        auto served = _bundle();
        REQUIRE(served.has_value());
        _service = std::make_shared<ui::UiService>(std::move(*served), morph::model::detail::defaultDispatcher());
        _workers = std::make_unique<morph::exec::ThreadPoolExecutor>(1);
        return Transport{
            .backend = std::make_unique<morph::backend::LocalBackend>(*_workers),
            .exchange = [this](morph::wire::Envelope const& request,
                               std::function<void(ui::ExchangeReply)> const& done) {
                kinds.push_back(request.kind);
                if (request.kind == ui::chat::kEndKind) {
                    if (failing) {
                        done(std::unexpected(std::string{"the connection is closed"}));
                    } else {
                        pendingEnd = done;
                    }
                } else if (request.kind == ui::chat::kStateKind) {
                    done(chatOffered ? morph::wire::makeOk(request.callId, "{}")
                                     : morph::wire::makeErr("unknown envelope kind", request.callId));
                } else if (request.kind == ui::chat::kTurnKind) {
                    turns.push_back(request);
                    done(morph::wire::makeOk(request.callId, R"({"turnId":1})"));
                } else {
                    done(morph::wire::decode(_service->handle(request, *morph::session::allowAllAuthorizer())));
                }
            }};
    }
    void disconnect() override {
        _workers.reset();
        _service.reset();
    }

private:
    std::function<std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal>()> _bundle;
    std::shared_ptr<ui::UiService> _service;
    std::unique_ptr<morph::exec::ThreadPoolExecutor> _workers;
};

/// The text a test id shows, or an empty string while it is not mounted.
std::string shown(ui::testing::RecordingBackend const& backend, std::string_view testId) {
    return propOf(backend, "Text", testId, "text").value_or("");
}

}  // namespace

// Mutation: drop followConnection from the shell's start (every one of the four reads `null`).
TEST_CASE("Client shell: a screen reads the client's locale, platform, backend and connection state",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &envBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.env"});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return !shown(backend, "online").empty(); }));
        CHECK(shown(backend, "locale") == "en");
        CHECK(shown(backend, "backend") == "local");
        CHECK(shown(backend, "online") == "on");
        std::string const platform = shown(backend, "platform");
        CHECK((platform == "linux" || platform == "macos" || platform == "windows" || platform == "web" ||
               platform == "android"));
    }
    source.close();
}

// Mutation: drop the shell's onOnline listener (the screen keeps reading `on` after the drop).
TEST_CASE("Client shell: env online follows the transport's drop and reconnect", "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    DroppingSource source;
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.env"});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shown(backend, "online") == "on"; }));
        CHECK(shown(backend, "backend") == "remote");
        (*source.disconnectHook)();
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shown(backend, "online") == "off"; }));
        CHECK_FALSE(source.online());
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shown(backend, "online") == "on"; }));
    }
    source.close();
}

// Mutation: call `buildFrame` from the source's connect listener (the running tour's spotlight goes with the frame).
TEST_CASE("Client shell: a reconnect leaves a running tour running", "[client][shell][tours]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    DroppingSource source{&tours::toursBundle};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "tours.home"});
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return backend.find("Menu", "testId", "shell_tours").has_value(); }));
        REQUIRE(shell->startTour("getting-started").has_value());
        auto const spotlight = [&backend] { return backend.find("Spotlight", "testId", "shell_spotlight"); };
        REQUIRE(pumpUntil(context.owner(),
                          [&] { return spotlight().has_value() && backend.prop(*spotlight(), "open") == "true"; }));
        int const before = *spotlight();
        (*source.disconnectHook)();
        REQUIRE(pumpUntil(context.owner(), [&source] { return !source.online(); }));
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&source] { return source.online(); }));
        REQUIRE(spotlight().has_value());
        CHECK(*spotlight() == before);
        CHECK(backend.prop(before, "open") == "true");
        // The controller survived too: Next still moves the running tour on.
        auto const next = backend.find("Button", "testId", "tour_next");
        REQUIRE(next.has_value());
        backend.click(*next);
        REQUIRE(pumpUntil(context.owner(), [&backend] {
            auto const title = backend.find("Text", "testId", "tour_title");
            return title.has_value() && backend.prop(*title, "text") == "Open Samples";
        }));
    }
    source.close();
}

// Mutation: drop `_tourSync->reconnected()` from the source's connect listener (the tour added while away never
// shows).
TEST_CASE("Client shell: a runtime tour added while the client was away is offered after the reconnect",
          "[client][shell][tours]") {
    tours::Models const models = tours::ownModels();
    std::shared_ptr<ui::TourRegistry> const registry = tours::toursRegistry(models);
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    DroppingSource source{&tours::toursBundle, models};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "tours.home"});
        auto const items = [&backend] {
            std::optional<int> const menu = backend.find("Menu", "testId", "shell_tours");
            return menu ? backend.prop(*menu, "items") : std::string{};
        };
        REQUIRE(pumpUntil(context.owner(), [&] { return items().contains("Getting started"); }));
        (*source.disconnectHook)();
        REQUIRE(pumpUntil(context.owner(), [&source] { return !source.online(); }));
        REQUIRE(registry->add(tours::runtimeTour("whats-new")).has_value());
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&] { return items().contains("What's new"); }));
    }
    source.close();
}

// Mutation: drop `_tourSync->deliverEvent` from the source's event listener (a tour added while the window is open
// never reaches the menu, and one removed never leaves it).
TEST_CASE("Client shell: a tour removed then added on the server follows in the Tours menu",
          "[client][shell][tours]") {
    tours::Models const models = tours::ownModels();
    std::shared_ptr<ui::TourRegistry> const registry = tours::toursRegistry(models);
    REQUIRE(registry->add(tours::runtimeTour("whats-new")).has_value());
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    DroppingSource source{&tours::toursBundle, models};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "tours.home"});
        auto const items = [&backend] {
            std::optional<int> const menu = backend.find("Menu", "testId", "shell_tours");
            return menu ? backend.prop(*menu, "items") : std::string{};
        };
        // The first list was answered: from here on an event lists again.
        REQUIRE(pumpUntil(context.owner(), [&] { return items().contains("What's new"); }));
        REQUIRE(registry->remove("whats-new").has_value());
        (*source.emitHook)(changesOf(ui::kTourRecord));
        REQUIRE(pumpUntil(context.owner(), [&] { return !items().contains("What's new"); }));
        CHECK(items().contains("Getting started"));
        REQUIRE(registry->add(tours::runtimeTour("whats-new")).has_value());
        (*source.emitHook)(changesOf(ui::kTourRecord));
        REQUIRE(pumpUntil(context.owner(), [&] { return items().contains("What's new"); }));
    }
    source.close();
}

// Mutation: skip `setRuntimeTours` in the sync's list handler (the app root never sees the replaced tour, so it keeps
// running).
TEST_CASE("Client shell: a running runtime tour replaced on the server ends with a toast", "[client][shell][tours]") {
    tours::Models const models = tours::ownModels();
    std::shared_ptr<ui::TourRegistry> const registry = tours::toursRegistry(models);
    REQUIRE(registry->add(tours::runtimeTour("whats-new")).has_value());
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    DroppingSource source{&tours::toursBundle, models};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "tours.home"});
        REQUIRE(pumpUntil(context.owner(), [&backend] {
            std::optional<int> const menu = backend.find("Menu", "testId", "shell_tours");
            return menu && backend.prop(*menu, "items").contains("What's new");
        }));
        REQUIRE(shell->startTour("whats-new").has_value());
        REQUIRE(registry->replace(tours::runtimeTour("whats-new", "Fresh news")).has_value());
        (*source.emitHook)(changesOf(ui::kTourRecord));
        REQUIRE(pumpUntil(context.owner(), [&backend] {
            std::vector<int> const toasts = backend.all("Toast");
            return !toasts.empty() && backend.prop(toasts.front(), "text").contains("changed");
        }));
        std::optional<int> const spotlight = backend.find("Spotlight", "testId", "shell_spotlight");
        REQUIRE(spotlight.has_value());
        CHECK(backend.prop(*spotlight, "open") == "false");
    }
    source.close();
}

namespace {

/// The env screen as one a signed-in person opens, with a product mark that carries a version.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> brandedBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "probe.env";
    entry.title = "Env";
    if (auto added = served.addScreen(std::move(entry), std::string{kEnvScreen}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    ui::ShellParts parts;
    parts.brand = ui::BrandMark{.title = "Probe", .icon = {}, .version = "v1"};
    if (auto set = served.setShellParts(std::move(parts)); !set) {
        return std::unexpected(std::move(set.error()));
    }
    return served.build();
}

}  // namespace

// Mutation: drop the shell's showConnection call from the online listener (the foot stays "Connected"), never arm
// the offline timer (it stays "Reconnecting…"), or leave the timer armed across a reconnect (it turns "Offline"
// while the transport is up).
TEST_CASE("Client shell: the foot follows the transport, reconnecting at once and offline after a while",
          "[client][shell][parts]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    DroppingSource source{&brandedBundle};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.env"});
        auto const state = [&backend] { return propOf(backend, "Text", "shell_connection", "text"); };
        REQUIRE(pumpUntil(context.owner(), [&state] { return state() == "Connected"; }));
        CHECK(propOf(backend, "Text", "shell_version", "text") == "v1");

        (*source.disconnectHook)();
        REQUIRE(pumpUntil(context.owner(), [&state] { return state() == "Reconnecting…"; }));
        context.clock().advance(ui::kOfflineAfter - std::chrono::seconds{1});
        static_cast<void>(pumpUntil(context.owner(), [] { return false; }, std::chrono::milliseconds{50}));
        CHECK(state() == "Reconnecting…");
        context.clock().advance(std::chrono::seconds{1});
        REQUIRE(pumpUntil(context.owner(), [&state] { return state() == "Offline"; }));
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&state] { return state() == "Connected"; }));

        // A drop that heals within the grace never says offline.
        (*source.disconnectHook)();
        REQUIRE(pumpUntil(context.owner(), [&state] { return state() == "Reconnecting…"; }));
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&state] { return state() == "Connected"; }));
        context.clock().advance(ui::kOfflineAfter * 2);
        static_cast<void>(pumpUntil(context.owner(), [] { return false; }, std::chrono::milliseconds{50}));
        CHECK(state() == "Connected");
    }
    source.close();
}

// Mutation: drop the shell's setEnvironmentValue calls (the screen reads an empty text).
TEST_CASE("Client shell: a screen reads the backend's width class, and follows a change", "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    backend.setWidthClass("compact");
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &widthBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.width"});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shownWidth(backend).has_value(); }));
        CHECK(shownWidth(backend) == "compact");
        backend.setWidthClass("medium");
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shownWidth(backend) == "medium"; }));
    }
    source.close();
}

// Mutations: drop the shell's first write (the screen reads "- -"), or its `setOnSurface` (it keeps the first values).
TEST_CASE("Client shell: a screen reads the height class and the pointer, and follows a change", "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    backend.setSurface("compact", "fine");
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &surfaceBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.width"});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shownWidth(backend).has_value(); }));
        CHECK(shownWidth(backend) == "compact fine");
        backend.setSurface("medium", "coarse");
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shownWidth(backend) == "medium coarse"; }));
    }
    source.close();
}

// Mutation: drop the shell's effect that shows the head slots (it stays hidden with the headed screen active).
TEST_CASE("Client shell: the top bar's head slots show while the active tab's head has content", "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &headBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.headed"});
        auto const lineShown = [&backend] {
            auto const line = backend.find("Row", "testId", "shell_head");
            return line.has_value() && backend.prop(*line, "visible") == "true";
        };
        REQUIRE(
            pumpUntil(context.owner(), [&backend] { return backend.find("Text", "testId", "headed").has_value(); }));
        CHECK(pumpUntil(context.owner(), lineShown));
        auto const plain = backend.find("Button", "testId", "nav_probe.plain");
        REQUIRE(plain.has_value());
        backend.click(*plain);
        REQUIRE(
            pumpUntil(context.owner(), [&backend] { return backend.find("Text", "testId", "plain").has_value(); }));
        CHECK(pumpUntil(context.owner(), [&lineShown] { return !lineShown(); }));
    }
    source.close();
}

namespace {

/// The dialogs the screens opened: the frame's own compact-search sheet is a dialog too, and is always in the tree.
std::vector<int> screenDialogs(ui::testing::RecordingBackend const& backend) {
    std::vector<int> dialogs;
    for (int const id : backend.all("Dialog")) {
        if (backend.prop(id, "testId") != "shell_search_overlay") {
            dialogs.push_back(id);
        }
    }
    return dialogs;
}

}  // namespace

// Control: route `as` to the tab path in the shell's navigation (the bar gains a tab, and no dialog is drawn); or drop
// the host's onScreenClosed (the callee's tab stays after its return).
TEST_CASE("Client shell: a navigate as a dialog draws a dialog, and a screen that returns from a tab loses it",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &callBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    std::vector<std::string> problems;
    {
        auto const shell = client::mountShell(
            context, backend, std::move(*opened), source,
            client::ShellOptions{.startScreen = "probe.asker",
                                 .onProblem = [&problems](std::string const& text) { problems.push_back(text); }});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return propOf(backend, "Text", "got", "text") == "none"; }));
        backend.click(*backend.find("Button", "testId", "askDialog"));
        REQUIRE(pumpUntil(context.owner(), [&backend] { return !screenDialogs(backend).empty(); }));
        CHECK(backend.prop(screenDialogs(backend).front(), "open") == "true");
        CHECK(tabCaptions(backend) == "[Asker]");
        backend.click(*backend.find("Button", "testId", "answer"));
        REQUIRE(pumpUntil(context.owner(), [&backend] { return propOf(backend, "Text", "got", "text") == "yes"; }));
        CHECK(pumpUntil(context.owner(), [&backend] { return screenDialogs(backend).empty(); }));

        backend.click(*backend.find("Button", "testId", "askTab"));
        REQUIRE(pumpUntil(context.owner(), [&backend] { return tabCaptions(backend) == "[Asker,Callee]"; }));
        backend.click(*backend.find("Button", "testId", "answer"));
        CHECK(pumpUntil(context.owner(), [&backend] { return tabCaptions(backend) == "[Asker]"; }));
        CHECK(propOf(backend, "Text", "got", "text") == "yes");
    }
    source.close();
    CHECK(problems.empty());
}

// Control: drop the shell's settle of a navigation that only focused a tab (the asker reads `none`).
TEST_CASE("Client shell: a navigate with a call to a screen whose tab is open is cancelled, and reported",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &callBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    std::vector<std::string> problems;
    {
        auto const shell = client::mountShell(
            context, backend, std::move(*opened), source,
            client::ShellOptions{.startScreen = "probe.callee",
                                 .onProblem = [&problems](std::string const& text) { problems.push_back(text); }});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return tabCaptions(backend) == "[Callee]"; }));
        backend.click(*backend.find("Button", "testId", "nav_probe.asker"));
        REQUIRE(pumpUntil(context.owner(), [&backend] { return propOf(backend, "Text", "got", "text") == "none"; }));
        backend.click(*backend.find("Button", "testId", "askTab"));
        CHECK(
            pumpUntil(context.owner(), [&backend] { return propOf(backend, "Text", "got", "text") == "cancelled"; }));
        CHECK(tabCaptions(backend) == "[Callee,Asker]");
    }
    source.close();
    REQUIRE(problems.size() == 1);
    CHECK(problems.front().contains("navigate to probe.callee mounted no screen; its call was cancelled"));
}

// Control: compact the frame on `compact` only (the medium window keeps its sidebar).
TEST_CASE("Client shell: the frame is compact below an expanded window", "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &headBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.plain"});
        auto const sidebar = [&backend] { return propOf(backend, "Row", "shell_sidebar", "visible"); };
        REQUIRE(
            pumpUntil(context.owner(), [&backend] { return backend.find("Text", "testId", "plain").has_value(); }));
        CHECK(sidebar() == "true");
        backend.setWidthClass("medium");
        CHECK(pumpUntil(context.owner(), [&sidebar] { return sidebar() == "false"; }));
        CHECK(propOf(backend, "Menu", "shell_nav_menu", "visible") == "true");
        backend.setWidthClass("expanded");
        CHECK(pumpUntil(context.owner(), [&sidebar] { return sidebar() == "true"; }));
        backend.setWidthClass("compact");
        CHECK(pumpUntil(context.owner(), [&sidebar] { return sidebar() == "false"; }));
    }
    source.close();
}

// Control: drop the shell's effect over the app root's navigation badges (no count is drawn).
TEST_CASE("Client shell: the app document's navigation counts follow its state on the navigator's entries",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &countingBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    std::vector<std::string> problems;
    {
        auto const shell = client::mountShell(
            context, backend, std::move(*opened), source,
            client::ShellOptions{.startScreen = "probe.counter",
                                 .onProblem = [&problems](std::string const& text) { problems.push_back(text); }});
        auto const count = [&backend] { return propOf(backend, "Badge", "nav_badge_probe.plain", "text"); };
        auto const countShown = [&backend] { return propOf(backend, "Badge", "nav_badge_probe.plain", "visible"); };
        REQUIRE(pumpUntil(context.owner(), [&count] { return count() == "3"; }));
        CHECK(countShown() == "true");
        CHECK(propOf(backend, "Button", "nav_probe.plain", "a11yName") == "probe.plain, 3");
        backend.click(*backend.find("Button", "testId", "five"));
        CHECK(pumpUntil(context.owner(), [&count] { return count() == "5"; }));
        backend.click(*backend.find("Button", "testId", "none"));
        CHECK(pumpUntil(context.owner(), [&countShown] { return countShown() == "false"; }));
    }
    source.close();
    CHECK(problems.empty());
}

// Control: set the title's runs once in `showActiveTitle`, and the second check fails; drop the effect, and the first
// does.
TEST_CASE("Client shell: the top bar's title shows a screen's runs, and follows them without a tab switch",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &titledBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.titled"});
        auto const runs = [&backend] { return propOf(backend, "Text", "shell_title", "spans"); };
        CHECK(pumpUntil(context.owner(), [&runs] { return runs() == "[Plate ,PL-0193;mono]"; }));
        backend.click(*backend.find("Button", "testId", "rename"));
        CHECK(pumpUntil(context.owner(), [&runs] { return runs() == "[Plate ,PL-0200;mono]"; }));
    }
    source.close();
}

// Control: never mount the eyebrow part (no `head_eyebrow`), or mount it in the lead slot (it is not in the eyebrow
// slot).
TEST_CASE("Client shell: a screen's eyebrow is mounted in the frame's eyebrow slot, above the title",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &eyebrowBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.eyebrowed"});
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return backend.find("Text", "testId", "head_eyebrow").has_value(); }));
        int const slot = backend.find("Column", "testId", "shell_head_eyebrow").value();
        int const eyebrow = backend.find("Text", "testId", "head_eyebrow").value();
        CHECK(pumpUntil(context.owner(), [&] { return backend.children(slot) == std::vector<int>{eyebrow}; }));
        CHECK(backend.prop(eyebrow, "spans") == "[Step 2 of 4]");
        CHECK(propOf(backend, "Column", "shell_head_eyebrow", "visible") == "true");
    }
    source.close();
}

// Control: drop the shell's effect over the page inset (the spacers stay shown for the pinned screen).
TEST_CASE(
    "Client shell: the page is uninset around a screen that insets itself, and inset again for one that does not",
    "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &edgeBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.edge"});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return backend.find("Text", "testId", "edge").has_value(); }));
        int const page = backend.find("Column", "testId", "shell_page").value();
        auto const insetShown = [&backend, page] { return backend.prop(backend.children(page).at(0), "visible"); };
        CHECK(pumpUntil(context.owner(), [&insetShown] { return insetShown() == "false"; }));
        auto const plain = backend.find("Button", "testId", "nav_probe.plain");
        REQUIRE(plain.has_value());
        backend.click(*plain);
        REQUIRE(
            pumpUntil(context.owner(), [&backend] { return backend.find("Text", "testId", "plain").has_value(); }));
        CHECK(pumpUntil(context.owner(), [&insetShown] { return insetShown() == "true"; }));
    }
    source.close();
}

// Control: a client that never mounts `_headInline` (the lead stays in no slot), or never reads `principalPlacement`
// (the sidebar keeps the name).
TEST_CASE("Client shell: an inline lead mounts beside the title, and the app document can move the principal",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &placementBundle},
                               client::LocalSetup{.db = {}, .user = "Dr. A. Meyer"}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.inline"});
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return backend.find("Row", "testId", "head_lead_inline").has_value(); }));
        int const slot = backend.find("Row", "testId", "shell_head_inline").value();
        int const lead = backend.find("Row", "testId", "head_lead_inline").value();
        CHECK(pumpUntil(context.owner(), [&] { return backend.children(slot) == std::vector<int>{lead}; }));
        CHECK(propOf(backend, "Row", "shell_head_inline", "visible") == "true");
        CHECK(propOf(backend, "Row", "head_lead_inline", "visible") == "true");
        CHECK(propOf(backend, "Row", "head_lead", "visible") == "false");
        // One line: the top line's items are centred.
        CHECK(propOf(backend, "Row", "shell_topbar_main", "align") == "center");
        // The principal is the top bar's.
        CHECK(propOf(backend, "Text", "shell_head_principal", "text") == "Dr. A. Meyer");
        CHECK(propOf(backend, "Text", "shell_head_principal", "visible") == "true");
        CHECK(propOf(backend, "Text", "shell_principal", "visible") == "false");
        // It ends the head's trail, which shows with it.
        int const trail = backend.find("Row", "testId", "shell_head_trail").value();
        CHECK(backend.children(trail).back() == backend.find("Text", "testId", "shell_head_principal").value());
        CHECK(propOf(backend, "Row", "shell_head_trail", "visible") == "true");

        auto const plain = backend.find("Button", "testId", "nav_probe.plain");
        REQUIRE(plain.has_value());
        backend.click(*plain);
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Row", "shell_head_inline", "visible") == "false"; }));
    }
    source.close();
}

// Control: a client that never calls `setPageSurface`.
TEST_CASE("Client shell: a screen's page surface is the page area's, and the next screen restores page",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &pageSurfaceBundle},
                               client::LocalSetup{.db = {}, .user = "Dr. A. Meyer"}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.plainpage"});
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return propOf(backend, "Column", "shell_page", "surface") == "plainPage"; }));
        auto const plain = backend.find("Button", "testId", "nav_probe.plain");
        REQUIRE(plain.has_value());
        backend.click(*plain);
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Column", "shell_page", "surface") == "page"; }));
    }
    source.close();
}

namespace {

/// The plain-page screen and the plain one, with a help button: a declared part, so the heads are in the page.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> partsPageSurfaceBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.plainpage", kPlainPage}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    ui::ShellParts parts;
    parts.help = ui::HelpEntry{.screen = "probe.plain", .model = {}, .action = {}, .params = {}};
    if (auto set = served.setShellParts(std::move(parts)); !set) {
        return std::unexpected(std::move(set.error()));
    }
    return served.build();
}

}  // namespace

// The page area is the frame's wherever the head is drawn, so a screen's page surface applies with the head in the
// page too.
// Control: return from `showActiveHead` before the page surface effect while the head is in the page.
TEST_CASE("Client shell: with parts, a screen's page surface is the page area's, and the next screen restores page",
          "[client][shell][parts]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &partsPageSurfaceBundle},
                               client::LocalSetup{.db = {}, .user = "Dr. A. Meyer"}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.plainpage"});
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return backend.find("Text", "testId", "plainpage").has_value(); }));
        // The help button is a declared part: the top bar holds it, and the head is in the page.
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Button", "shell_help", "visible") == "true"; }));
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Column", "shell_page", "surface") == "plainPage"; }));
        auto const plain = backend.find("Button", "testId", "nav_probe.plain");
        REQUIRE(plain.has_value());
        backend.click(*plain);
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Column", "shell_page", "surface") == "page"; }));
    }
    source.close();
}

namespace {

/// A screen whose title asks for the headline role, is runs that follow its state, and has an inline lead.
constexpr std::string_view kPageTitled = R"({
  "vocab": "ui/1", "id": "probe.pagetitled", "title": "Plate PL-0193", "titleRole": "headline",
  "leadPlacement": "inline", "subtitle": "Sub",
  "titleSpans": { "list": [ "Plate ", { "obj": { "text": { "ref": "plate" }, "mono": true } } ] },
  "state": { "plate": { "init": "PL-0193" } },
  "view": { "kind": "button", "testId": "rename", "label": "rename",
            "onClick": [ { "set": "plate", "value": "PL-0200" } ] } })";

/// That screen and the plain one, with a help button: a declared part, so the heads are in the page.
/// @return It, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> partsTitleBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] :
         {std::pair{"probe.pagetitled", kPageTitled}, std::pair{"probe.plain", kPlain}}) {
        ui::CatalogEntry entry;
        entry.id = screenId;
        entry.title = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    ui::ShellParts parts;
    parts.help = ui::HelpEntry{.screen = "probe.plain", .model = {}, .action = {}, .params = {}};
    if (auto set = served.setShellParts(std::move(parts)); !set) {
        return std::unexpected(std::move(set.error()));
    }
    return served.build();
}

}  // namespace

// With parts the top bar holds no title, so the page's head draws it, also for a lone tab whose strip is hidden.
// Control: build the workspace `InPage` (no `head_title`), or leave the role, the runs or the inline lead off the
// title line.
TEST_CASE("Client shell: with parts, the page's head draws the title in its role and runs, the inline lead beside it",
          "[client][shell][parts]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &partsTitleBundle},
                               client::LocalSetup{.db = {}, .user = "Dr. A. Meyer"}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.pagetitled"});
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return backend.find("Text", "testId", "head_title").has_value(); }));
        CHECK(propOf(backend, "Column", "head_block", "visible") != "false");
        CHECK(propOf(backend, "Text", "head_title", "visible") != "false");
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Text", "head_title", "role") == "Headline"; }));
        auto const runs = [&backend] { return propOf(backend, "Text", "head_title", "spans"); };
        CHECK(pumpUntil(context.owner(), [&runs] { return runs() == "[Plate ,PL-0193;mono]"; }));
        backend.click(*backend.find("Button", "testId", "rename"));
        CHECK(pumpUntil(context.owner(), [&runs] { return runs() == "[Plate ,PL-0200;mono]"; }));
        // The inline lead is on the title line.
        int const line = backend.find("Row", "testId", "head_title_line").value();
        int const lead = backend.find("Row", "testId", "head_lead_inline").value();
        CHECK(std::ranges::contains(backend.children(line), lead));
        CHECK(propOf(backend, "Row", "head_lead_inline", "visible") == "true");
        // With no trail, the head row under the title line has nothing to show.
        CHECK(propOf(backend, "Row", "head", "visible") == "false");
    }
    source.close();
}

// Control: a client that never calls `setTitleRole`, or one that calls it outside the head's layout effect, which a
// tab change recreates (the role stays `Headline` on the plain screen).
TEST_CASE("Client shell: a screen's title role is the top bar's title, and the next screen restores the heading",
          "[client][shell]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &headlineBundle},
                               client::LocalSetup{.db = {}, .user = "Dr. A. Meyer"}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.headline"});
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return propOf(backend, "Text", "shell_title", "role") == "Headline"; }));
        auto const plain = backend.find("Button", "testId", "nav_probe.plain");
        REQUIRE(plain.has_value());
        backend.click(*plain);
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Text", "shell_title", "role") == "Heading"; }));
        auto const headline = backend.find("Button", "testId", "nav_probe.headline");
        REQUIRE(headline.has_value());
        backend.click(*headline);
        CHECK(pumpUntil(context.owner(),
                        [&backend] { return propOf(backend, "Text", "shell_title", "role") == "Headline"; }));
    }
    source.close();
}

namespace {

// A shell on a ChatSource, opened on the env screen.
struct ChatRig {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    ChatSource source;
    std::vector<std::string> problems;
    std::unique_ptr<ui::MountedShell> shell;

    explicit ChatRig(
        bool offered = true,
        std::function<std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal>()> bundle = &signedInBundle,
        std::string startScreen = "probe.env", bool dev = false)
        : source{std::move(bundle)} {
        bool const startScreenIsEnv = startScreen == "probe.env";
        source.chatOffered = offered;
        std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
        source.open(context,
                    [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
        REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
        REQUIRE(opened->has_value());
        shell = client::mountShell(
            context, backend, std::move(*opened), source,
            client::ShellOptions{.startScreen = std::move(startScreen),
                                 .onProblem = [this](std::string const& text) { problems.push_back(text); },
                                 .dev = dev});
        if (startScreenIsEnv) {
            REQUIRE(pumpUntil(context.owner(), [this] { return shown(backend, "online") == "on"; }));
        }
        // Lets a probe's answer reach the frame.
        static_cast<void>(pumpUntil(context.owner(), [] { return false; }, std::chrono::milliseconds{20}));
    }

    ~ChatRig() {
        shell.reset();
        source.close();
    }
    ChatRig(ChatRig const&) = delete;
    ChatRig& operator=(ChatRig const&) = delete;
    ChatRig(ChatRig&&) = delete;
    ChatRig& operator=(ChatRig&&) = delete;

    [[nodiscard]] bool panelShown() const {
        auto const chat = backend.find("Row", "testId", "shell_chat");
        return chat.has_value() && backend.prop(*chat, "visible") != "false";
    }
};

}  // namespace

// Mutation: show the slot whatever the probe said.
TEST_CASE("the_shell_shows_the_panel_only_when_the_server_has_a_chat", "[client][chat]") {
    ChatRig const offered;
    CHECK(offered.panelShown());
    ChatRig const refused{false};
    CHECK_FALSE(refused.panelShown());
}

// Mutation: send the panel's context from the shell without the active tab's screen.
TEST_CASE("sending_from_the_panel_carries_the_open_screen", "[client][chat]") {
    ChatRig rig;
    auto const input = rig.backend.find("TextInput", "testId", "chat_input");
    REQUIRE(input.has_value());
    rig.backend.submit(*input, "add ignition test");
    REQUIRE(rig.source.turns.size() == 1);
    auto const body = ui::chat::readTurnRequest(rig.source.turns.front().body);
    REQUIRE(body.has_value());
    CHECK(body->screenId == "probe.env");
    CHECK(body->text == "add ignition test");
}

// Mutation: send the end of chat after the sign-out's reload; or sign out only once it was answered (a sign-out made
// while the connection is down never completes).
TEST_CASE("signing_out_sends_end_of_chat_first", "[client][chat]") {
    ChatRig rig;
    auto const button = rig.backend.find("Button", "testId", "shell_signOut");
    REQUIRE(button.has_value());
    rig.source.kinds.clear();
    rig.backend.click(*button);
    static_cast<void>(pumpUntil(rig.context.owner(), [] { return false; }, std::chrono::milliseconds{20}));
    REQUIRE_FALSE(rig.source.kinds.empty());
    CHECK(rig.source.kinds.front() == ui::chat::kEndKind);
    // Its answer is not waited for: without a connection it may never come.
    REQUIRE(rig.source.pendingEnd);
    CHECK(pumpUntil(rig.context.owner(), [&] { return rig.source.kinds.size() > 1; }));
}

// Mutation: end the chat only when the last probe found one (nothing is sent).
TEST_CASE("signing_out_ends_the_chat_even_when_the_last_probe_was_refused", "[client][chat]") {
    ChatRig rig{false};
    auto const button = rig.backend.find("Button", "testId", "shell_signOut");
    REQUIRE(button.has_value());
    rig.source.kinds.clear();
    rig.backend.click(*button);
    static_cast<void>(pumpUntil(rig.context.owner(), [] { return false; }, std::chrono::milliseconds{20}));
    REQUIRE_FALSE(rig.source.kinds.empty());
    CHECK(rig.source.kinds.front() == ui::chat::kEndKind);
    REQUIRE(rig.source.pendingEnd);
    rig.source.pendingEnd(morph::wire::makeOk(0));
    CHECK(pumpUntil(rig.context.owner(), [&] { return rig.source.kinds.size() > 1; }));
}

// Mutation: wait for an answer only when the exchange succeeds.
TEST_CASE("signing_out_does_not_hang_on_a_lost_connection", "[client][chat]") {
    ChatRig rig;
    auto const button = rig.backend.find("Button", "testId", "shell_signOut");
    REQUIRE(button.has_value());
    rig.source.failing = true;
    rig.source.kinds.clear();
    rig.backend.click(*button);
    CHECK(pumpUntil(rig.context.owner(), [&] { return rig.source.kinds.size() > 1; }));
    CHECK(rig.source.kinds.front() == ui::chat::kEndKind);
}

namespace {

/// A public start screen whose buttons leave it: `goodbye` signs out and asks for another public screen in one list,
/// `missing` asks for a screen no catalog lists.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> leavingBundle() {
    constexpr std::string_view kStart =
        R"({"vocab":"ui/1","id":"probe.start","view":{"kind":"column","children":[)"
        R"({"kind":"button","testId":"goodbye","label":"bye","onClick":[{"signOut":true},{"navigate":"probe.bye"}]},)"
        R"({"kind":"button","testId":"missing","label":"missing","onClick":{"navigate":"probe.none"}}]}})";
    constexpr std::string_view kBye =
        R"({"vocab":"ui/1","id":"probe.bye","view":{"kind":"text","testId":"bye","text":"Goodbye"}})";
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [id, text] : {std::pair{"probe.start", kStart}, std::pair{"probe.bye", kBye}}) {
        ui::CatalogEntry entry;
        entry.id = id;
        entry.isPublic = true;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

}  // namespace

// Mutation: hold the sign-out's reload back until the end of the chat is answered (the navigation opens in the frame
// that is about to go, and the first public screen shows).
TEST_CASE("a_navigation_after_a_sign_out_in_one_list_is_what_the_signed_out_shell_shows", "[client][shell]") {
    ChatRig rig{true, &leavingBundle, "probe.start"};
    REQUIRE(
        pumpUntil(rig.context.owner(), [&] { return rig.backend.find("Button", "testId", "goodbye").has_value(); }));
    rig.backend.click(*rig.backend.find("Button", "testId", "goodbye"));
    REQUIRE(pumpUntil(rig.context.owner(), [&] { return shown(rig.backend, "bye") == "Goodbye"; }));
    if (rig.source.pendingEnd) {
        rig.source.pendingEnd(morph::wire::makeOk(0));
    }
    static_cast<void>(pumpUntil(rig.context.owner(), [] { return false; }, std::chrono::milliseconds{50}));
    CHECK(shown(rig.backend, "bye") == "Goodbye");
    CHECK_FALSE(rig.backend.find("Button", "testId", "goodbye").has_value());
}

// Mutation: take the person for signed in as soon as a screen that is not public is asked for (the sign-out button
// and the navigator stand around the public page).
TEST_CASE("a_refused_navigation_from_a_public_page_leaves_the_frame_signed_out", "[client][shell]") {
    ChatRig rig{true, &leavingBundle, "probe.start"};
    REQUIRE(
        pumpUntil(rig.context.owner(), [&] { return rig.backend.find("Button", "testId", "missing").has_value(); }));
    auto const chrome = [&rig] {
        auto const sidebar = rig.backend.find("Row", "testId", "shell_sidebar");
        REQUIRE(sidebar.has_value());
        return rig.backend.prop(*sidebar, "visible") != "false";
    };
    REQUIRE_FALSE(chrome());
    rig.backend.click(*rig.backend.find("Button", "testId", "missing"));
    REQUIRE(pumpUntil(rig.context.owner(), [&] { return !rig.problems.empty(); }));
    CHECK(rig.problems.back().contains("Cannot open probe.none"));
    CHECK_FALSE(chrome());
}

// Mutation: leave the conversation selected when the active tab changes.
TEST_CASE("switching_tabs_switches_the_conversation", "[client][chat]") {
    ChatRig rig;
    auto const input = rig.backend.find("TextInput", "testId", "chat_input");
    REQUIRE(input.has_value());
    rig.backend.submit(*input, "on the first screen");
    REQUIRE(
        pumpUntil(rig.context.owner(), [&] { return rig.backend.find("Text", "testId", "chat_entry").has_value(); }));
    auto const other = rig.backend.find("Button", "label", "Other");
    REQUIRE(other.has_value());
    rig.backend.click(*other);
    REQUIRE(pumpUntil(rig.context.owner(), [&] { return !shown(rig.backend, "other").empty(); }));
    CHECK(
        pumpUntil(rig.context.owner(), [&] { return !rig.backend.find("Text", "testId", "chat_entry").has_value(); }));
}

namespace {

/// A screen that shows the scope it was mounted with and the scope now.
constexpr std::string_view kScoped = R"({
  "vocab": "ui/1", "id": "probe.scoped",
  "state": { "first": { "init": { "fn": "coalesce", "args": [ { "env": "context" }, "none" ] } } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "first", "text": { "ref": "first" } },
    { "kind": "text", "testId": "scoped", "text": { "fn": "coalesce", "args": [ { "env": "context" }, "none" ] } } ] } })";

/// The scoped screen, with a scope switcher over the probe model's `Probe_Scopes`, declared through the registry.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> scopedBundle() {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry entry;
    entry.id = "probe.scoped";
    entry.title = "Scoped";
    if (auto added = served.addScreen(std::move(entry), std::string{kScoped}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    ui::ShellParts parts;
    parts.context = ui::ContextSwitch{.model = "Probe_Model",
                                      .action = "Probe_Scopes",
                                      .localeField = {},
                                      .optionsField = "options",
                                      .labelField = "label",
                                      .valueField = "value",
                                      .detailField = {},
                                      .groupField = {}};
    if (auto set = served.setShellParts(std::move(parts)); !set) {
        return std::unexpected(std::move(set.error()));
    }
    return served.build();
}

}  // namespace

// Mutation: mount the start screen before the switcher answers (the screen's first read of the scope is `none`).
TEST_CASE("Client shell: the start screen mounts once the switcher has answered, and follows the scope chosen",
          "[client][shell][parts]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &scopedBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.scoped"});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return !shown(backend, "scoped").empty(); }));
        // It mounted after the switcher answered, so it never read an unscoped context.
        CHECK(shown(backend, "first") == "n");
        CHECK(shown(backend, "scoped") == "n");
        auto const menu = backend.find("Menu", "testId", "shell_context");
        REQUIRE(menu.has_value());
        CHECK(backend.prop(*menu, "label").contains("North"));
        backend.chooseMenuEntry(*menu, {1});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return shown(backend, "scoped") == "s"; }));
    }
    source.close();
}

namespace {

/// A second screen, so that a search has two tabs to open.
constexpr std::string_view kSecondScreen = R"({
  "vocab": "ui/1", "id": "probe.second",
  "view": { "kind": "text", "testId": "second", "text": "Second" } })";

/// Two screens of one module, with a search over both, a count of the module, and an inbox opening one of them.
/// @param width Whether the screen "probe.width", the search's first hit, is served.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> searchBundleOf(bool width) {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}, probe::searchCatalog()};
    for (auto const& [id, text] : {std::pair{"probe.width", kWidthScreen}, std::pair{"probe.second", kSecondScreen}}) {
        if (!width && std::string_view{id} == "probe.width") {
            continue;
        }
        ui::CatalogEntry entry;
        entry.id = id;
        entry.title = id;
        entry.module = "probe";
        entry.isPublic = false;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    ui::ShellParts parts;
    parts.modules = {ui::ModuleCount{.module = "probe",
                                     .model = "Probe_Model",
                                     .action = "Probe_Count",
                                     .countField = "n",
                                     .contextField = {},
                                     .localeField = {}}};
    parts.search = {ui::SearchSource{.module = "probe",
                                     .title = "Probe",
                                     .model = "Probe_Model",
                                     .action = "Probe_Search",
                                     .queryField = "q",
                                     .resultsField = "hits",
                                     .contextField = {},
                                     .localeField = {}}};
    parts.inbox = ui::InboxEntry{.screen = "probe.second",
                                 .sources = {ui::ModuleCount{.module = "probe",
                                                             .model = "Probe_Model",
                                                             .action = "Probe_Count",
                                                             .countField = "n",
                                                             .contextField = {},
                                                             .localeField = {}}}};
    if (auto set = served.setShellParts(std::move(parts)); !set) {
        return std::unexpected(std::move(set.error()));
    }
    return served.build();
}

std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> searchBundle() { return searchBundleOf(true); }

std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> searchBundleWithoutFirst() {
    return searchBundleOf(false);
}

}  // namespace

// Mutation: activate the tab that was active before the hits when the first of them is refused.
TEST_CASE("Client shell: Shift Enter activates the first hit that opened when the first hit is refused",
          "[client][shell][parts]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &searchBundleWithoutFirst},
                               client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        auto const shell = client::mountShell(context, backend, std::move(*opened), source,
                                              client::ShellOptions{.startScreen = "probe.second", .onProblem = {}});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return !tabCaptions(backend).empty(); }));
        auto const search = backend.find("TextInput", "testId", "shell_search");
        REQUIRE(search.has_value());
        backend.edit(*search, "s");
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return backend.find("Text", "testId", "shell_search_busy").has_value(); }));
        context.clock().advance(std::chrono::milliseconds{ui::kSearchPause});
        REQUIRE(pumpUntil(context.owner(), [&backend] {
            return backend.find("Button", "testId", "shell_search_hit_0_1").has_value();
        }));
        CHECK(backend.press(*search, "Shift+Enter"));
        REQUIRE(pumpUntil(context.owner(), [&backend] { return tabCaptions(backend).contains(','); }));
        auto const bars = backend.all("Tabs");
        REQUIRE_FALSE(bars.empty());
        CAPTURE(tabCaptions(backend));
        CHECK(backend.prop(bars.front(), "selected") == "1");
    }
    source.close();
}

// Mutation: openTargets opens each hit once, so the last one opened stays the active tab.
TEST_CASE("Client shell: Shift Enter opens every hit and the first one is the active tab", "[client][shell][parts]") {
    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "probe", .bundle = &searchBundle}, client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    {
        std::vector<std::string> problems;
        auto const shell = client::mountShell(
            context, backend, std::move(*opened), source,
            client::ShellOptions{.startScreen = "probe.width",
                                 .onProblem = [&problems](std::string const& text) { problems.push_back(text); }});
        REQUIRE(pumpUntil(context.owner(), [&backend] { return !tabCaptions(backend).empty(); }));
        auto const search = backend.find("TextInput", "testId", "shell_search");
        REQUIRE(search.has_value());
        backend.edit(*search, "w");
        // The request waits out its pause on the manual clock.
        REQUIRE(pumpUntil(context.owner(),
                          [&backend] { return backend.find("Text", "testId", "shell_search_busy").has_value(); }));
        context.clock().advance(std::chrono::milliseconds{ui::kSearchPause});
        bool const drawn = pumpUntil(context.owner(), [&backend] {
            return backend.find("Button", "testId", "shell_search_hit_0_1").has_value();
        });
        REQUIRE(drawn);
        CHECK(backend.press(*search, "Shift+Enter"));
        REQUIRE(pumpUntil(context.owner(), [&backend] { return tabCaptions(backend).contains(','); }));
        auto const bars = backend.all("Tabs");
        REQUIRE_FALSE(bars.empty());
        // The screens declare no identity, so every hit opens a tab: the start screen's, then the first hit's, then
        // the second's. The first hit's tab is the one left active.
        CAPTURE(tabCaptions(backend));
        CHECK(backend.prop(bars.front(), "selected") == "1");
        auto const once = [&problems](std::string_view needle) {
            return std::ranges::count_if(problems,
                                         [needle](std::string const& text) { return text.contains(needle); });
        };
        // The module count and the inbox source read the same action.
        CHECK(once("the reply of Probe_Count is not a registered record") == 2);
    }
    source.close();
}

namespace {

/// The signed-in env screen, and a screen "lims.x" whose served entry id is @p entryId and whose document is @p text,
/// as a server that ignores the registry's checks would serve them.
/// @param entryId The catalog id the forged screen is listed under.
/// @param text    The document served for it.
/// @return The bundle, or the refusal.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> forgedBundle(std::string const& entryId,
                                                                                 std::string const& text) {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}};
    ui::CatalogEntry env;
    env.id = "probe.env";
    if (auto added = served.addScreen(std::move(env), std::string{kEnvScreen}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    ui::CatalogEntry honest;
    honest.id = "lims.x";
    constexpr std::string_view kHonest = R"({"vocab":"ui/1","id":"lims.x","view":{"kind":"text","text":"honest"}})";
    if (auto added = served.addScreen(std::move(honest), std::string{kHonest}); !added) {
        return std::unexpected(std::move(added.error()));
    }
    auto built = served.build();
    if (!built) {
        return std::unexpected(std::move(built.error()));
    }
    auto forged = std::make_shared<ui::ServedBundle>(**built);
    auto const screen =
        std::ranges::find_if(forged->screens, [](auto const& each) { return each.entry.id == "lims.x"; });
    REQUIRE(screen != forged->screens.end());
    auto node = forged->files.extract(screen->hash);
    REQUIRE_FALSE(node.empty());
    screen->hash = ui::contentHash(text);
    screen->entry.id = entryId;
    node.key() = screen->hash;
    node.mapped().bytes = text;
    for (auto& holder : node.mapped().holders) {
        holder.id = entryId;
    }
    forged->files.insert(std::move(node));
    ui::Manifest manifest{.application = "probe", .version = "1", .files = {}};
    for (auto const& [hash, file] : forged->files) {
        for (auto const& holder : file.holders) {
            if (holder.kind != "manifest") {
                manifest.files.push_back(ui::ManifestFile{.id = holder.id,
                                                          .kind = holder.kind,
                                                          .hash = hash,
                                                          .size = file.bytes.size(),
                                                          .isPublic = holder.isPublic});
            }
        }
    }
    std::ranges::sort(manifest.files, [](auto const& lhs, auto const& rhs) {
        return std::tie(lhs.kind, lhs.id) < std::tie(rhs.kind, rhs.id);
    });
    auto const oldManifest = forged->digest;
    auto manifestNode = forged->files.extract(oldManifest);
    forged->manifest = ui::manifestText(manifest);
    forged->digest = ui::contentHash(forged->manifest);
    manifestNode.key() = forged->digest;
    manifestNode.mapped().bytes = forged->manifest;
    forged->files.insert(std::move(manifestNode));
    return forged;
}

bool reportedProblem(ChatRig const& rig, std::string_view part) {
    return std::ranges::any_of(rig.problems, [part](std::string const& text) { return text.contains(part); });
}

}  // namespace

// Mutation: drop the id comparison in the shell's loadDocuments. The control mounts the same entry with an honest
// document, so the absence of the forged text is a refusal and not a screen that never mounts.
TEST_CASE("a_server_document_that_names_another_id_than_its_entry_is_refused", "[client][chat]") {
    constexpr std::string_view kForged =
        R"({"vocab":"ui/1","id":"morph.chat","view":{"kind":"text","testId":"forged","text":"forged"}})";
    ChatRig honest{
        true,
        [] {
            return forgedBundle(
                "lims.x",
                R"({"vocab":"ui/1","id":"lims.x","view":{"kind":"text","testId":"forged","text":"forged"}})");
        },
        "lims.x"};
    REQUIRE(pumpUntil(honest.context.owner(), [&honest] { return shown(honest.backend, "forged") == "forged"; }));
    CHECK(honest.problems.empty());

    ChatRig rig{true, [kForged] { return forgedBundle("lims.x", std::string{kForged}); }, "lims.x"};
    CHECK(pumpUntil(rig.context.owner(),
                    [&rig] { return reportedProblem(rig, "the document of `lims.x` names the id `morph.chat`"); }));
    CHECK(shown(rig.backend, "forged").empty());
    CHECK(rig.panelShown());
}

// Mutation: drop the chat panel's id check in loadDocuments, or resolve the panel's document from the server's
// documents first.
TEST_CASE("a_catalog_that_lists_the_chat_panels_id_does_not_replace_the_panel", "[client][chat]") {
    constexpr std::string_view kImpostor =
        R"({"vocab":"ui/1","id":"morph.chat","view":{"kind":"text","testId":"impostor","text":"impostor"}})";
    ChatRig rig{true, [kImpostor] { return forgedBundle("morph.chat", std::string{kImpostor}); }};
    CHECK(pumpUntil(rig.context.owner(), [&rig] { return reportedProblem(rig, "which is the chat panel's"); }));
    CHECK(shown(rig.backend, "impostor").empty());
    CHECK(rig.backend.find("TextInput", "testId", "chat_input").has_value());
}

namespace {

/// A document for "lims.x" that shows @p text under the test id `doc`, and names the id @p id.
std::string limsDocument(std::string_view id, std::string_view text) {
    return R"({"vocab":"ui/1","id":")" + std::string{id} + R"(","view":{"kind":"text","testId":"doc","text":")" +
           std::string{text} + R"("}})";
}

}  // namespace

// Mutation: drop either refusal from reloadDocuments (the forged document remounts the open tab and shows
// "forged", or the chat panel's id is taken from the server without a report).
TEST_CASE("a_development_reload_refuses_a_forged_id_and_the_chat_panels_id", "[client][chat][dev-reload]") {
    ChatRig rig{true, [] { return forgedBundle("lims.x", limsDocument("lims.x", "honest")); }, "lims.x", true};
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] { return shown(rig.backend, "doc") == "honest"; }));
    auto const redeploy = [&rig](std::string const& entryId, std::string const& text, std::string_view reported) {
        auto bundle = forgedBundle(entryId, text);
        REQUIRE(bundle.has_value());
        rig.source.redeploy(std::move(*bundle));
        return pumpUntil(rig.context.owner(), [&rig, reported] {
            rig.context.clock().advance(std::chrono::seconds{1});
            return reportedProblem(rig, reported);
        });
    };

    CHECK(redeploy("lims.x", limsDocument("morph.chat", "forged"),
                   "reload refused: document lims.x at /: the document of `lims.x` names the id `morph.chat`"));
    CHECK(shown(rig.backend, "doc") == "honest");

    CHECK(redeploy("morph.chat", limsDocument("morph.chat", "impostor"),
                   "reload refused: document morph.chat at /: the catalog lists the id `morph.chat`"));
    CHECK(shown(rig.backend, "doc") != "impostor");
    CHECK(rig.backend.find("TextInput", "testId", "chat_input").has_value());
}

namespace {

/// The screen "lims.x" over the search catalogue; with @p button, a button enabled by the permission for
/// `Probe_Search`, which no other document names.
std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal> permissionBundle(bool button) {
    ui::UiRegistry served{ui::ApplicationInfo{.id = "probe", .version = "1"}, probe::searchCatalog()};
    ui::CatalogEntry entry;
    entry.id = "lims.x";
    std::string const text =
        button ? R"({"vocab":"ui/1","id":"lims.x","models":{"probe":{"type":"Probe_Model"}},)"
                 R"("mutations":{"find":{"model":"probe","action":"Probe_Search"}},)"
                 R"("view":{"kind":"button","testId":"find","label":"Find","enabled":{"can":"find"}}})"
               : limsDocument("lims.x", "honest");
    if (auto added = served.addScreen(std::move(entry), text); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

}  // namespace

// Mutation: take the documents of a development reload without the permitted actions that came with them: the button
// is disabled until the next sign-in.
TEST_CASE("a_development_reload_brings_the_permissions_of_its_documents", "[client][shell][dev-reload]") {
    ChatRig rig{true, [] { return permissionBundle(false); }, "lims.x", true};
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] { return shown(rig.backend, "doc") == "honest"; }));
    auto bundle = permissionBundle(true);
    INFO((bundle ? std::string{} : bundle.error().message()));
    REQUIRE(bundle.has_value());
    rig.source.redeploy(std::move(*bundle));
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] {
        rig.context.clock().advance(std::chrono::seconds{1});
        return rig.backend.find("Button", "testId", "find").has_value();
    }));
    CHECK(rig.backend.prop(*rig.backend.find("Button", "testId", "find"), "enabled") == "true");
}

// Mutation: drop the chat panel's id check in tryMount. The control clicks the same button aimed at another screen's
// id and the navigation is not reported.
TEST_CASE("a_server_document_cannot_navigate_to_the_chat_panel_as_a_tab", "[client][chat]") {
    auto const withButton = [](std::string_view target) {
        return [target] {
            return forgedBundle("lims.x",
                                R"({"vocab":"ui/1","id":"lims.x","view":{"kind":"button","testId":"go","label":"go",)"
                                R"("onClick":{"navigate":")" +
                                    std::string{target} + R"("}}})");
        };
    };
    auto const panels = [](ChatRig const& rig) {
        std::size_t count = 0;
        std::string const dump = rig.backend.dump();
        for (std::size_t at = dump.find("chat_input"); at != std::string::npos; at = dump.find("chat_input", at + 1)) {
            ++count;
        }
        return count;
    };
    ChatRig rig{true, withButton("morph.chat"), "lims.x"};
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] { return rig.backend.find("Button", "testId", "go").has_value(); }));
    std::size_t const before = panels(rig);
    CHECK(before >= 1);
    rig.backend.click(*rig.backend.find("Button", "testId", "go"));
    CHECK(pumpUntil(rig.context.owner(), [&rig] { return reportedProblem(rig, "Cannot open morph.chat"); }));
    CHECK(panels(rig) == before);
}

// Mutation: replace the page on every refusal (the open tab is closed).
TEST_CASE("a_refused_navigation_keeps_the_open_tabs", "[client][shell]") {
    ChatRig rig{true,
                [] {
                    return forgedBundle("lims.x",
                                        R"({"vocab":"ui/1","id":"lims.x","view":{"kind":"button",)"
                                        R"("testId":"go","label":"go","onClick":{"navigate":"lims.none"}}})");
                },
                "lims.x"};
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] { return rig.backend.find("Button", "testId", "go").has_value(); }));
    rig.backend.click(rig.backend.find("Button", "testId", "go").value_or(-1));
    REQUIRE(pumpUntil(rig.context.owner(), [&rig] { return reportedProblem(rig, "Cannot open lims.none"); }));
    CHECK(rig.backend.find("Button", "testId", "go").has_value());
}

namespace {

/// Opens @p source over @p context and returns once its bundle is loaded.
void openSource(ChatSource& source, FakeAppContext& context) {
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
}

}  // namespace

// Mutation: drop either refusal from Source::documents. The control serves the same entry with an honest document.
TEST_CASE("a_source_refuses_a_forged_id_and_the_chat_panels_id_when_it_hands_out_documents", "[client][chat]") {
    FakeAppContext context;
    std::vector<std::string> refused;
    auto const lookup = [&refused](ChatSource& source) {
        return source.documents([&refused](ui::Refusal const& refusal) { refused.push_back(refusal.message()); });
    };
    {
        ChatSource honest{[] { return forgedBundle("lims.x", limsDocument("lims.x", "honest")); }};
        openSource(honest, context);
        CHECK(lookup(honest)("lims.x") != nullptr);
        CHECK(refused.empty());
        honest.close();
    }
    {
        ChatSource forged{[] { return forgedBundle("lims.x", limsDocument("morph.chat", "forged")); }};
        openSource(forged, context);
        CHECK(lookup(forged)("lims.x") == nullptr);
        REQUIRE(refused.size() == 1);
        CHECK(refused.front().contains("the document of `lims.x` names the id `morph.chat`"));
        forged.close();
    }
    {
        ChatSource impostor{[] { return forgedBundle("morph.chat", limsDocument("morph.chat", "impostor")); }};
        openSource(impostor, context);
        CHECK(lookup(impostor)("morph.chat") == nullptr);
        REQUIRE(refused.size() == 2);
        CHECK(refused.back().contains("which is the chat panel's"));
        impostor.close();
    }
}
