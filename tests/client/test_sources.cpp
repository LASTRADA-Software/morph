// SPDX-License-Identifier: Apache-2.0

// First, ahead of every header that brings view.hpp: GCC's -Wshadow reports value.hpp's enumerator `Type::Key` when
// view.hpp's `ui::Key` was declared before it.
// clang-format off
#include <morph/ui/value.hpp>
// clang-format on

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <morph/client/browser_files.hpp>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/core/backend.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/frontend.hpp>
#include <morph/ui/service.hpp>
#include <morph/ui/service_client.hpp>
#include <morph/ui/testing/memory_history.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <testkit/fake_app_context.hpp>
#include <testkit/wait.hpp>
#include <utility>
#include <vector>

#include "probe_app.hpp"

using morph::client::LocalSetup;
using morph::client::LocalSource;
using morph::client::ShellOptions;
using morph::examples::testing::FakeAppContext;
using morph::examples::testing::pumpUntil;
using Opened = std::expected<morph::ui::Bundle, morph::ui::ConnectError>;

namespace {

/// What a shell reported.
struct ShellLog {
    std::vector<std::string> problems;
    std::vector<std::string> mounted;

    ShellOptions options(std::string start = {}) {
        return ShellOptions{.startScreen = std::move(start),
                            .onProblem = [this](std::string const& problem) { problems.push_back(problem); },
                            .onMounted = [this](std::string const& screenId) { mounted.push_back(screenId); }};
    }
};

/// The text a widget with @p testId shows, or nothing when there is none.
std::optional<std::string> textOf(morph::ui::testing::RecordingBackend const& backend, std::string const& testId) {
    auto const found = backend.find("Text", "testId", testId);
    if (!found) {
        return std::nullopt;
    }
    return backend.prop(*found, "text");
}

/// Opens @p source on @p context and waits for its answer.
Opened openAndWait(FakeAppContext& context, morph::ui::AppSource& source) {
    std::optional<Opened> opened;
    source.open(context, [&opened](Opened result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
    return std::move(opened).value();
}

}  // namespace

TEST_CASE("LocalSource: opens the linked application's bundle, verified, through the UI service in process",
          "[client][source]") {
    FakeAppContext context;
    LocalSource source{probe::app(), LocalSetup{}};
    CHECK(source.bundle() == nullptr);  // nothing delivered yet
    CHECK(source.catalogReply() == nullptr);
    Opened const opened = openAndWait(context, source);
    REQUIRE(opened.has_value());
    CHECK(source.bundle() != nullptr);
    CHECK(source.catalogReply() != nullptr);
    CHECK(opened->applicationId == "probe");
    CHECK(opened->documents.contains("probe.home"));
    CHECK(opened->documents.contains("probe.other"));
    CHECK(source.screens() == std::vector<std::string>{"probe.home", "probe.other"});
    source.close();
}

// Mutation: mount the bundle's last screen instead of the first — the answer text is missing.
TEST_CASE("Client shell: mounts the start screen, and the query's answer crosses the bridge", "[client][shell]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{probe::app(), LocalSetup{}};
    ShellLog log;
    {
        auto shell = morph::client::mountShell(context, backend, openAndWait(context, source), source, log.options());
        CHECK(log.mounted == std::vector<std::string>{"probe.home"});
        CHECK(pumpUntil(context.owner(), [&] { return textOf(backend, "answer") == "answer 42"; }));
        CHECK(log.problems.empty());
    }
    source.close();
}

// Mutation: mount the navigated screen from inside the click handler — the old screen is destroyed under its own
// handler (ASan) or the mount order changes.
TEST_CASE("Client shell: a document's navigate opens the screen as a tab and shows it, after the handler returns",
          "[client][shell]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{probe::app(), LocalSetup{}};
    ShellLog log;
    {
        auto shell = morph::client::mountShell(context, backend, openAndWait(context, source), source, log.options());
        auto const next = backend.find("Button", "testId", "next");
        REQUIRE(next.has_value());
        backend.click(next.value());
        CHECK(log.mounted == std::vector<std::string>{"probe.home"});  // posted, not yet run
        CHECK(pumpUntil(context.owner(), [&] { return textOf(backend, "other").has_value(); }));
        CHECK(log.mounted == std::vector<std::string>{"probe.home", "probe.other"});
        // Two tabs, the new one selected; the first keeps its screen, hidden.
        auto const tabs = backend.find("Tabs", "selected", "1");
        REQUIRE(tabs.has_value());
        CHECK(textOf(backend, "answer").has_value());
    }
    source.close();
}

TEST_CASE("Client shell: --screen picks the start screen; an unknown one is shown as a problem", "[client][shell]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{probe::app(), LocalSetup{}};
    ShellLog log;
    {
        auto shell = morph::client::mountShell(context, backend, openAndWait(context, source), source,
                                               log.options("probe.other"));
        CHECK(log.mounted == std::vector<std::string>{"probe.other"});
    }
    ShellLog missing;
    {
        auto shell = morph::client::mountShell(context, backend, openAndWait(context, source), source,
                                               missing.options("probe.none"));
        CHECK(missing.mounted.empty());
        REQUIRE(missing.problems.size() == 1);
        CHECK(missing.problems.front() == "Cannot open probe.none: unknown screen");
        CHECK(backend.find("Text", "text", "Cannot open probe.none: unknown screen").has_value());
    }
    source.close();
}

// Mutation: mount a moved-to entry from a posted task (the history pushes it, and forward is lost).
TEST_CASE("Client shell: the shown screen's route is kept in the history, and back and forward reopen it",
          "[client][shell][route-history]") {
    using Entries = std::vector<std::string>;
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{probe::app(), LocalSetup{}};
    ShellLog log;
    morph::ui::testing::MemoryHistory history;
    {
        ShellOptions options = log.options();
        options.history = &history;
        auto shell =
            morph::client::mountShell(context, backend, openAndWait(context, source), source, std::move(options));
        CHECK(history.entries() == Entries{"probe.home"});
        auto const next = backend.find("Button", "testId", "next");
        REQUIRE(next.has_value());
        backend.click(next.value());
        REQUIRE(pumpUntil(context.owner(), [&] { return textOf(backend, "other").has_value(); }));
        CHECK(history.entries() == Entries{"probe.home", "probe.other"});

        REQUIRE(history.back());
        CHECK(log.mounted == Entries{"probe.home", "probe.other", "probe.home"});
        CHECK(pumpUntil(context.owner(), [&] { return textOf(backend, "answer") == "answer 42"; }));
        REQUIRE(history.forward());
        CHECK(log.mounted.back() == "probe.other");
        CHECK(history.entries() == Entries{"probe.home", "probe.other"});
        CHECK(history.index() == 1);

        history.follow("probe.none");  // an address the user typed, for a screen there is not
        CHECK(log.mounted.back() == "probe.home");
        CHECK(history.entries() == Entries{"probe.home", "probe.other", "probe.home"});
        CHECK(log.problems.empty());
    }
    source.close();
}

// Mutation: ignore the history's route at start (the start screen mounts instead of probe.other).
TEST_CASE("Client shell: a reloaded page opens the route it holds, and a route it cannot open shows the start screen",
          "[client][shell][route-history]") {
    using Entries = std::vector<std::string>;
    for (auto const& [initial, expected] : {std::pair<std::string, std::string>{"probe.other", "probe.other"},
                                            std::pair<std::string, std::string>{"probe.none", "probe.home"},
                                            std::pair<std::string, std::string>{"probe.home?x=1", "probe.home"}}) {
        CAPTURE(initial);
        FakeAppContext context;
        morph::ui::testing::RecordingBackend backend;
        LocalSource source{probe::app(), LocalSetup{}};
        ShellLog log;
        morph::ui::testing::MemoryHistory history{initial};
        {
            ShellOptions options = log.options();
            options.history = &history;
            auto shell =
                morph::client::mountShell(context, backend, openAndWait(context, source), source, std::move(options));
            CHECK(log.mounted == Entries{expected});
            CHECK(history.entries() == Entries{expected});
        }
        source.close();
    }
}

// Mutation: open the history's route even when a start screen is named (probe.other mounts).
TEST_CASE("Client shell: a start screen asked for by name wins over the history's route",
          "[client][shell][route-history]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{probe::app(), LocalSetup{}};
    ShellLog log;
    morph::ui::testing::MemoryHistory history{"probe.other"};
    {
        ShellOptions options = log.options("probe.home");
        options.history = &history;
        auto shell =
            morph::client::mountShell(context, backend, openAndWait(context, source), source, std::move(options));
        CHECK(log.mounted == std::vector<std::string>{"probe.home"});
        CHECK(history.entries() == std::vector<std::string>{"probe.home"});
    }
    source.close();
}

TEST_CASE("Client shell: a source that did not open is shown, not mounted", "[client][shell]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{probe::app(), LocalSetup{}};
    ShellLog log;
    auto shell = morph::client::mountShell(context, backend,
                                           std::unexpected(morph::ui::ConnectError{
                                               .kind = morph::ui::ConnectError::Kind::Unreachable, .message = "down"}),
                                           source, log.options());
    CHECK(log.mounted.empty());
    CHECK(log.problems == std::vector<std::string>{"Cannot open the application: down"});
    CHECK(backend.find("Text", "text", "Cannot open the application: down").has_value());
}

namespace {

/// A source whose exchange the test answers by hand.
class ManualSource final : public morph::client::Source {
public:
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the test answers and inspects these.
    std::vector<std::function<void(morph::ui::ExchangeReply)>> waiting;
    int sent = 0;
    std::chrono::milliseconds timeout{0};
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

protected:
    [[nodiscard]] std::expected<Transport, morph::ui::ConnectError> connect(
        morph::ui::AppContext& /*context*/) override {
        _workers = std::make_unique<morph::exec::ThreadPoolExecutor>(1);
        return Transport{.backend = std::make_unique<morph::backend::LocalBackend>(*_workers),
                         .exchange = [this](morph::wire::Envelope const& /*request*/,
                                            std::function<void(morph::ui::ExchangeReply)> done) {
                             ++sent;
                             waiting.push_back(std::move(done));
                         }};
    }
    [[nodiscard]] std::chrono::milliseconds openTimeout() const override { return timeout; }
    void disconnect() override { _workers.reset(); }

private:
    std::unique_ptr<morph::exec::ThreadPoolExecutor> _workers;

public:
    ~ManualSource() override { close(); }
    ManualSource() = default;
    ManualSource(ManualSource const&) = delete;
    ManualSource& operator=(ManualSource const&) = delete;
    ManualSource(ManualSource&&) = delete;
    ManualSource& operator=(ManualSource&&) = delete;
};

}  // namespace

// Mutation: drop the liveness check in the guarded exchange — the closed source sends a second request.
TEST_CASE("Source: once closed, it delivers nothing and sends nothing more", "[client][source]") {
    FakeAppContext context;
    ManualSource source;
    int readies = 0;
    source.open(context, [&readies](Opened /*result*/) { ++readies; });
    REQUIRE(source.sent == 1);  // the ui-hello
    source.close();
    // The hello's reply arrives after the close: the client would fetch the manifest next.
    morph::wire::Envelope reply;
    reply.kind = "ok";
    reply.body = R"({"application":"probe","version":"1","vocabularies":["ui/1","expr/1"],"digest":"sha256:)" +
                 std::string(64, '0') + R"("})";
    source.waiting.front()(reply);
    CHECK(source.sent == 1);
    CHECK(readies == 0);
}

// Mutation: leave the timeout unarmed — the source never answers.
TEST_CASE("Source: a source that does not answer in time is reported unreachable, once", "[client][source]") {
    FakeAppContext context;
    ManualSource source;
    source.timeout = std::chrono::milliseconds{100};
    std::vector<Opened> answers;
    source.open(context, [&answers](Opened result) { answers.push_back(std::move(result)); });
    context.clock().advance(std::chrono::milliseconds{99});
    static_cast<void>(pumpUntil(context.owner(), [] { return false; }, std::chrono::milliseconds{20}));
    CHECK(answers.empty());
    context.clock().advance(std::chrono::milliseconds{1});
    REQUIRE(pumpUntil(context.owner(), [&answers] { return !answers.empty(); }));
    REQUIRE_FALSE(answers.front().has_value());
    CHECK(answers.front().error().kind == morph::ui::ConnectError::Kind::Unreachable);
    // A reply after the timeout delivers nothing more.
    source.waiting.front()(std::unexpected(std::string{"late"}));
    CHECK(answers.size() == 1);
}

TEST_CASE("Source: switching backends is refused", "[client][source]") {
    ManualSource source;
    std::optional<std::string> refusal;
    source.switchBackend(morph::ui::Backend{.name = "local"}, [&refusal](std::expected<void, std::string> done) {
        if (!done) {
            refusal = done.error();
        }
    });
    REQUIRE(refusal.has_value());
    CHECK(refusal.value() == "this client does not switch backends; the switch to `local` is the hosting layer's");
}

namespace {

/// The start screen of the reloading tests, first as served, then as changed: the same state, a different label.
constexpr std::string_view kCounterServed =
    R"({"vocab":"ui/1","id":"dev.counter","state":{"count":{"type":"int","init":0}},)"
    R"("view":{"kind":"column","children":[)"
    R"({"kind":"text","testId":"count","text":{"fn":"format","args":["count {0}",{"ref":"count"}]}},)"
    R"({"kind":"button","testId":"bump","label":"bump","onClick":[{"set":"count","value":5}]}]}})";
constexpr std::string_view kCounterEdited =
    R"({"vocab":"ui/1","id":"dev.counter","state":{"count":{"type":"int","init":0}},)"
    R"("view":{"kind":"column","children":[)"
    R"({"kind":"text","testId":"count","text":{"fn":"format","args":["edited {0}",{"ref":"count"}]}}]}})";

/// A UI service serving one screen, @p text.
std::shared_ptr<morph::ui::UiService> serving(std::string_view text) {
    morph::ui::UiRegistry served{morph::ui::ApplicationInfo{.id = "dev", .version = "1"}};
    morph::ui::CatalogEntry entry;
    entry.id = "dev.counter";
    auto const added = served.addScreen(std::move(entry), std::string{text});
    REQUIRE(added);
    auto built = served.build();
    REQUIRE(built);
    return std::make_shared<morph::ui::UiService>(std::move(*built));
}

/// A source whose server the test redeploys: its exchange answers through whichever service it holds now, and counts
/// the `ui-hello` requests.
class RedeployedSource final : public morph::client::Source {
public:
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the test redeploys and counts.
    std::shared_ptr<morph::ui::UiService> service = serving(kCounterServed);
    int hellos = 0;
    // While set, a `ui-hello` is counted and its reply held, never sent: a poll in flight.
    bool holdHellos = false;
    std::vector<std::function<void(morph::ui::ExchangeReply)>> held;
    std::vector<morph::wire::Envelope> heldRequests;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

    RedeployedSource() = default;
    ~RedeployedSource() override { close(); }
    RedeployedSource(RedeployedSource const&) = delete;
    RedeployedSource& operator=(RedeployedSource const&) = delete;
    RedeployedSource(RedeployedSource&&) = delete;
    RedeployedSource& operator=(RedeployedSource&&) = delete;

protected:
    [[nodiscard]] std::expected<Transport, morph::ui::ConnectError> connect(
        morph::ui::AppContext& /*context*/) override {
        _workers = std::make_unique<morph::exec::ThreadPoolExecutor>(1);
        return Transport{
            .backend = std::make_unique<morph::backend::LocalBackend>(*_workers),
            .exchange = [this](morph::wire::Envelope const& request,
                               std::function<void(morph::ui::ExchangeReply)> const& done) {
                if (request.kind == "ui-hello") {
                    ++hellos;
                    if (holdHellos) {
                        held.push_back(done);
                        heldRequests.push_back(request);
                        return;
                    }
                }
                done(morph::wire::decode(service->handle(request, *morph::session::allowAllAuthorizer())));
            }};
    }
    void disconnect() override { _workers.reset(); }

private:
    std::unique_ptr<morph::exec::ThreadPoolExecutor> _workers;
};

}  // namespace

// Mutation: leave `_polling` set across close() (a poll in flight at the close stops every later poll of the source).
TEST_CASE("Source: a poll is sent after the source is closed and opened again, whether or not one was in flight",
          "[client][source][dev-reload]") {
    bool const inFlight = GENERATE(false, true);
    CAPTURE(inFlight);
    FakeAppContext context;
    RedeployedSource source;
    REQUIRE(openAndWait(context, source).has_value());
    if (inFlight) {
        source.holdHellos = true;
        source.poll([](std::vector<std::string> const&) {});
        REQUIRE(pumpUntil(context.owner(), [&source] { return source.held.size() == 1; }));
        source.holdHellos = false;
    }
    source.close();
    REQUIRE(openAndWait(context, source).has_value());
    int const hellosAtOpen = source.hellos;
    source.poll([](std::vector<std::string> const&) {});
    CHECK(pumpUntil(context.owner(), [&] { return source.hellos > hellosAtOpen; }, std::chrono::milliseconds{500}));
    source.close();
    source.held.clear();
}

// Mutation: leave `dev` out of the shell's options (or never arm the poll) — the edited label never shows.
// Mutation: arm the poll whatever `dev` says — the production case sends a second ui-hello.
TEST_CASE(
    "Client shell: in development mode a changed served document remounts the shown screen, keeping its state; "
    "without it nothing is polled",
    "[client][shell][dev-reload]") {
    std::vector<bool> modes{false};
    modes.push_back(true);
    for (bool const dev : modes) {
        CAPTURE(dev);
        FakeAppContext context;
        morph::ui::testing::RecordingBackend backend;
        RedeployedSource source;
        ShellLog log;
        std::vector<std::vector<std::string>> reloads;
        ShellOptions options = log.options();
        options.dev = dev;
        options.onReloaded = [&reloads](std::vector<std::string> const& remounted) { reloads.push_back(remounted); };
        {
            auto const shell =
                morph::client::mountShell(context, backend, openAndWait(context, source), source, std::move(options));
            REQUIRE(log.mounted == std::vector<std::string>{"dev.counter"});
            auto const bump = backend.find("Button", "testId", "bump");
            REQUIRE(bump.has_value());
            backend.click(bump.value());
            REQUIRE(pumpUntil(context.owner(), [&] { return textOf(backend, "count") == "count 5"; }));
            int const hellosAtMount = source.hellos;

            source.service = serving(kCounterEdited);  // the server's document changes
            for (int second = 0; second < 3; ++second) {
                context.clock().advance(std::chrono::seconds{1});
                static_cast<void>(pumpUntil(
                    context.owner(), [&] { return textOf(backend, "count") == "edited 5"; },
                    std::chrono::milliseconds{50}));
            }
            if (dev) {
                CHECK(textOf(backend, "count") == "edited 5");  // remounted, and the state kept
                CHECK_FALSE(backend.find("Button", "testId", "bump").has_value());
                CHECK(source.hellos > hellosAtMount);
                REQUIRE_FALSE(reloads.empty());
                CHECK(reloads.front() == std::vector<std::string>{"dev.counter"});
            } else {
                CHECK(textOf(backend, "count") == "count 5");
                CHECK(source.hellos == hellosAtMount);  // the digest is read once per connection
                CHECK(reloads.empty());
            }
            CHECK(log.mounted == std::vector<std::string>{"dev.counter"});  // remounted in place, not navigated
            CHECK(log.problems.empty());
        }
        source.close();
    }
}

// Mutation: hide the frame whenever no sign-in happened (the probe has none, so its sidebar would never show); or
// drop the navigator's setCurrent from showActiveTitle (no entry is selected).
TEST_CASE("Client shell: the frame's navigator opens a screen as a tab and marks it current", "[client][shell]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{probe::app(), LocalSetup{}};
    ShellLog log;
    {
        auto const shell =
            morph::client::mountShell(context, backend, openAndWait(context, source), source, log.options());
        auto const sidebar = backend.find("Row", "testId", "shell_sidebar");
        REQUIRE(sidebar.has_value());
        CHECK(backend.prop(*sidebar, "visible") != "false");
        auto const entry = backend.find("Button", "testId", "nav_probe.other");
        REQUIRE(entry.has_value());
        auto const home = backend.find("Button", "testId", "nav_probe.home");
        REQUIRE(home.has_value());
        CHECK(backend.prop(*home, "selected") == "true");  // the start screen's entry is the current one
        CHECK(backend.prop(*entry, "style") == "Item");
        backend.click(*entry);
        CHECK(pumpUntil(context.owner(), [&] { return textOf(backend, "other").has_value(); }));
        CHECK(log.mounted == std::vector<std::string>{"probe.home", "probe.other"});
        // Opening a screen makes its entry the current one.
        CHECK(backend.prop(*entry, "selected") == "true");
        CHECK(backend.prop(*home, "selected") == "false");
        CHECK(log.problems.empty());
    }
    source.close();
}

namespace {

/// A public login screen that signs in through `Probe_Login`.
constexpr std::string_view kLogin =
    R"({"vocab":"ui/1","id":"probe.login","models":{"probe":{"type":"Probe_Model"}},)"
    R"("mutations":{"login":{"model":"probe","action":"Probe_Login","onSuccess":[{"signIn":{"from":"login"}}]}},)"
    R"("view":{"kind":"column","children":[)"
    R"({"kind":"button","testId":"login","label":"Log in","onClick":[{"run":"login"}]}]}})";

/// The probe's screens behind a public login.
std::expected<std::shared_ptr<morph::ui::ServedBundle const>, morph::ui::Refusal> withLogin() {
    morph::ui::UiRegistry served{morph::ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.login", kLogin}, std::pair{"probe.home", probe::kHome},
                                         std::pair{"probe.other", probe::kOther}}) {
        morph::ui::CatalogEntry entry;
        entry.id = screenId;
        entry.isPublic = screenId == std::string_view{"probe.login"};
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

/// Whether the frame's sidebar and top bar both show (`true`), both are hidden (`false`), or neither holds.
std::optional<bool> chromeShown(morph::ui::testing::RecordingBackend const& backend) {
    auto const sidebar = backend.find("Row", "testId", "shell_sidebar");
    auto const topBar = backend.find("Column", "testId", "shell_topbar");
    if (!sidebar || !topBar) {
        return std::nullopt;
    }
    bool const side = backend.prop(*sidebar, "visible") != "false";
    bool const top = backend.prop(*topBar, "visible") != "false";
    return side == top ? std::optional<bool>{side} : std::nullopt;
}

}  // namespace

// Mutation: show the chrome whenever the catalog lists a screen beyond the public ones (a local source's does before
// any sign-in, so the login shows the navigation, the principal and Sign out).
TEST_CASE("Client shell: the frame shows its chrome only while signed in, or on a start that is not public",
          "[client][shell]") {
    using Entries = std::vector<std::string>;
    auto const shellOver = [](std::string start, morph::ui::IHistory* history, auto const& check) {
        FakeAppContext context;
        morph::ui::testing::RecordingBackend backend;
        LocalSource source{morph::client::LocalApp{.name = "probe", .bundle = &withLogin, .setUp = {}},
                           LocalSetup{.db = {}, .user = "alice"}};
        ShellLog log;
        ShellOptions options = log.options(std::move(start));
        options.history = history;
        options.signIn = [](morph::ui::Value const& /*reply*/) {
            return std::optional<morph::client::SignedIn>{morph::client::SignedIn{.principal = "alice", .token = "t"}};
        };
        {
            auto const shell =
                morph::client::mountShell(context, backend, openAndWait(context, source), source, std::move(options));
            check(context, backend, log);
        }
        source.close();
    };
    SECTION("signed out on the public login; signed in after the sign-in; signed out again after the sign-out") {
        shellOver({}, nullptr, [](FakeAppContext& context, auto& backend, ShellLog& log) {
            REQUIRE(log.mounted == Entries{"probe.login"});
            CHECK(chromeShown(backend) == false);
            CHECK(textOf(backend, "shell_principal").value_or("?").empty());
            backend.click(*backend.find("Button", "testId", "login"));
            REQUIRE(pumpUntil(context.owner(), [&] { return chromeShown(backend) == true; }));
            CHECK(textOf(backend, "shell_principal") == "alice");
            CHECK(log.mounted.back() == "probe.home");
            backend.click(*backend.find("Button", "testId", "shell_signOut"));
            REQUIRE(pumpUntil(context.owner(), [&] { return chromeShown(backend) == false; }));
            CHECK(log.mounted.back() == "probe.login");
            CHECK(log.problems.empty());
        });
    }
    SECTION("compact, the navigation menu's last entry signs out, described by the principal") {
        shellOver({}, nullptr, [](FakeAppContext& context, auto& backend, ShellLog& log) {
            backend.click(*backend.find("Button", "testId", "login"));
            REQUIRE(pumpUntil(context.owner(), [&] { return chromeShown(backend) == true; }));
            backend.setWidthClass("compact");
            auto const menu = backend.find("Menu", "testId", "shell_nav_menu");
            REQUIRE(menu.has_value());
            REQUIRE(pumpUntil(context.owner(), [&] { return backend.prop(*menu, "visible") == "true"; }));
            std::string const items = backend.prop(*menu, "items");
            CHECK(items.ends_with(",;separator,Sign out;description=alice]"));
            // The last top-level entry: one past the commas outside every submenu.
            std::size_t depth = 0;
            std::size_t last = 0;
            for (char const character : items) {
                depth += character == '[' ? 1U : 0U;
                depth -= character == ']' ? 1U : 0U;
                last += character == ',' && depth == 1 ? 1U : 0U;
            }
            backend.chooseMenuEntry(*menu, {last});
            REQUIRE(pumpUntil(context.owner(), [&] { return chromeShown(backend) == false; }));
            CHECK(log.mounted.back() == "probe.login");
        });
    }
    SECTION("a start screen named by --screen that is not public shows the chrome from the start") {
        shellOver("probe.home", nullptr, [](FakeAppContext& /*context*/, auto& backend, ShellLog& log) {
            REQUIRE(log.mounted == Entries{"probe.home"});
            CHECK(chromeShown(backend) == true);
            CHECK(textOf(backend, "shell_principal") == "alice");
        });
    }
    SECTION("a start whose history route names a screen that is not public shows the chrome") {
        morph::ui::testing::MemoryHistory history{"probe.other"};
        shellOver({}, &history, [](FakeAppContext& /*context*/, auto& backend, ShellLog& log) {
            REQUIRE(log.mounted == Entries{"probe.other"});
            CHECK(chromeShown(backend) == true);
        });
    }
}

namespace {

/// An app document with a state `x` of 7, whose `onUnmount` says goodbye through `notify`.
constexpr std::string_view kAppDocument =
    R"({"vocab":"ui/1","id":"app","state":{"x":{"init":7}},"onUnmount":[{"notify":"bye"}]})";

/// A screen that reads and writes the app document's `x`.
constexpr std::string_view kReadsApp =
    R"({"vocab":"ui/1","id":"probe.app","view":{"kind":"column","children":[)"
    R"({"kind":"text","testId":"appX","text":{"fn":"format","args":["x {0}",{"ref":"app.x"}]}},)"
    R"({"kind":"button","testId":"bump","label":"Bump","onClick":{"set":"app.x","value":8}}]}})";

/// The public login, the screen that reads `app.x`, and the app document.
std::expected<std::shared_ptr<morph::ui::ServedBundle const>, morph::ui::Refusal> withAppDocument() {
    morph::ui::UiRegistry served{morph::ui::ApplicationInfo{.id = "probe", .version = "1"}};
    for (auto const& [screenId, text] : {std::pair{"probe.login", kLogin}, std::pair{"probe.app", kReadsApp}}) {
        morph::ui::CatalogEntry entry;
        entry.id = screenId;
        entry.isPublic = screenId == std::string_view{"probe.login"};
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    if (auto added = served.addFile(
            morph::ui::BundleFile{.kind = "app", .id = "app", .bytes = std::string{kAppDocument}, .isPublic = true});
        !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

/// How many times a toast has shown "bye": each is one root's `onUnmount`.
std::size_t goodbyes(morph::ui::testing::RecordingBackend const& backend) {
    return static_cast<std::size_t>(std::ranges::count_if(backend.log(), [](std::string const& line) {
        return line.starts_with("set Toast") && line.ends_with(" text=bye");
    }));
}

}  // namespace

// Mutation: let the frame's Sign out call the shell's own sign-out alone (the file the user picked stays held).
TEST_CASE("Client shell: the frame's Sign out releases the browser's files, as a document's signOut does",
          "[client][shell][browser-files]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{morph::client::LocalApp{.name = "probe", .bundle = &withLogin, .setUp = {}},
                       LocalSetup{.db = {}, .user = "alice"}};
    ShellLog log;
    ShellOptions options = log.options({});
    options.signIn = [](morph::ui::Value const& /*reply*/) {
        return std::optional<morph::client::SignedIn>{morph::client::SignedIn{.principal = "alice", .token = "t"}};
    };
    auto const files = std::make_shared<morph::client::BrowserFileTable>();
    options.browserFiles = files;
    {
        auto const shell =
            morph::client::mountShell(context, backend, openAndWait(context, source), source, std::move(options));
        backend.click(*backend.find("Button", "testId", "login"));
        REQUIRE(pumpUntil(context.owner(), [&] { return chromeShown(backend) == true; }));
        std::string const token =
            files->add(morph::client::BrowserFile{.name = "a.csv", .mediaType = "text/csv", .bytes = "x"});
        REQUIRE(files->find(token) != nullptr);
        backend.click(*backend.find("Button", "testId", "shell_signOut"));
        REQUIRE(pumpUntil(context.owner(), [&] { return chromeShown(backend) == false; }));
        CHECK(files->find(token) == nullptr);
        CHECK(log.mounted.back() == "probe.login");
    }
    source.close();
}

// Control: drop the shell's mountApp call — the text reads `x null`.
TEST_CASE("Client shell: the app document is mounted with each frame, and its root goes before the session changes",
          "[client][shell]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{morph::client::LocalApp{.name = "probe", .bundle = &withAppDocument, .setUp = {}},
                       LocalSetup{.db = {}, .user = "alice"}};
    ShellLog log;
    ShellOptions options = log.options("probe.app");
    options.signIn = [](morph::ui::Value const& /*reply*/) {
        return std::optional<morph::client::SignedIn>{morph::client::SignedIn{.principal = "alice", .token = "t"}};
    };
    {
        auto const shell =
            morph::client::mountShell(context, backend, openAndWait(context, source), source, std::move(options));
        REQUIRE(pumpUntil(context.owner(), [&] { return textOf(backend, "appX") == "x 7"; }));
        backend.click(*backend.find("Button", "testId", "bump"));
        REQUIRE(pumpUntil(context.owner(), [&] { return textOf(backend, "appX") == "x 8"; }));
        CHECK(goodbyes(backend) == 0);
        backend.click(*backend.find("Button", "testId", "shell_signOut"));
        REQUIRE(pumpUntil(context.owner(), [&] { return log.mounted.back() == "probe.login"; }));
        CHECK(goodbyes(backend) == 1);
        backend.click(*backend.find("Button", "testId", "login"));
        REQUIRE(pumpUntil(context.owner(), [&] { return textOf(backend, "appX").has_value(); }));
        // A new root, from the app document's init; the root mounted for the signed-out frame said goodbye too.
        CHECK(textOf(backend, "appX") == "x 7");
        CHECK(goodbyes(backend) == 2);
        CHECK(log.problems.empty());
    }
    source.close();
}

namespace {

// A local backend whose connect hook the test fires, as a transport does after each connect. `reconnect` replays a
// transport's reconnect: the connect hook, then the bridge's reconnect handler posted to its executor. It logs each
// bind and execute, in order.
class ConnectingBackend final : public morph::backend::LocalBackend {
public:
    // While set, no call reaches the server.
    // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): the test drops the connection.
    std::atomic<bool> offline{false};

    using LocalBackend::LocalBackend;
    void setConnectHandler(std::function<void()> const& handler) override { *_handler = handler; }
    void setReconnectHandler(std::function<void()> handler, morph::exec::IExecutor* exec) override {
        _reconnect = std::move(handler);
        _reconnectExec = exec;
    }
    [[nodiscard]] std::shared_ptr<std::function<void()>> handler() const { return _handler; }

    morph::async::Completion<morph::exec::detail::ModelId> bindModel(morph::backend::detail::BindRequest request,
                                                                     morph::exec::IExecutor& cbExec) override {
        note("bind");
        return LocalBackend::bindModel(std::move(request), cbExec);
    }
    void executeInto(morph::exec::detail::ModelId mid, morph::backend::detail::ActionCall call,
                     morph::exec::IExecutor* cbExec,
                     std::shared_ptr<morph::async::detail::ISettleSink> sink) override {
        note("execute");
        if (offline) {
            sink->settleException(std::make_exception_ptr(morph::backend::DisconnectedError{}));
            return;
        }
        LocalBackend::executeInto(mid, std::move(call), cbExec, std::move(sink));
    }

    void reconnect() {
        (*_handler)();
        if (_reconnect && _reconnectExec != nullptr) {
            _reconnectExec->post(_reconnect);
        }
    }

    std::vector<std::string> calls() {
        std::scoped_lock const lock{_mutex};
        return _calls;
    }
    void clearCalls() {
        std::scoped_lock const lock{_mutex};
        _calls.clear();
    }

private:
    void note(std::string call) {
        std::scoped_lock const lock{_mutex};
        _calls.push_back(std::move(call));
    }

    std::shared_ptr<std::function<void()>> _handler = std::make_shared<std::function<void()>>();
    std::function<void()> _reconnect;
    morph::exec::IExecutor* _reconnectExec = nullptr;
    std::mutex _mutex;
    std::vector<std::string> _calls;
};

// The probe application behind a server-like transport: the UI service answers the `ui-*` kinds in process, the
// exchange answers `watch` itself, as `RemoteServer` does, and every request's kind is logged in order.
class ReconnectingSource final : public morph::client::Source {
public:
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the test fires and inspects these.
    std::vector<std::string> kinds;
    std::vector<std::string> watchBodies;
    std::shared_ptr<std::function<void()>> connectHook;
    ConnectingBackend* backend = nullptr;
    bool refuseHello = false;
    // The request kinds that fail, as over a connection that has dropped.
    std::set<std::string, std::less<>> failing;
    // Serves the bundle whose catalog names a model, so that the source asks for its schemas.
    bool namesModels = false;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

    ReconnectingSource() = default;
    ~ReconnectingSource() override { close(); }
    ReconnectingSource(ReconnectingSource const&) = delete;
    ReconnectingSource& operator=(ReconnectingSource const&) = delete;
    ReconnectingSource(ReconnectingSource&&) = delete;
    ReconnectingSource& operator=(ReconnectingSource&&) = delete;

protected:
    [[nodiscard]] std::expected<Transport, morph::ui::ConnectError> connect(
        morph::ui::AppContext& /*context*/) override {
        auto served = namesModels ? probe::agentBundle() : probe::bundle();
        REQUIRE(served.has_value());
        _service =
            std::make_shared<morph::ui::UiService>(std::move(*served), morph::model::detail::defaultDispatcher());
        _workers = std::make_unique<morph::exec::ThreadPoolExecutor>(1);
        auto made = std::make_unique<ConnectingBackend>(*_workers);
        backend = made.get();
        connectHook = made->handler();
        return Transport{
            .backend = std::move(made),
            .exchange =
                [this](morph::wire::Envelope const& request,
                       std::function<void(morph::ui::ExchangeReply)> const& done) {
                    kinds.push_back(request.kind);
                    if (failing.contains(request.kind)) {
                        done(std::unexpected(std::string{"disconnected"}));
                        return;
                    }
                    if (request.kind == "watch" || request.kind == "unwatch" || request.kind == "schemas") {
                        if (request.kind != "schemas") {
                            watchBodies.push_back(request.body);
                        }
                        morph::wire::Envelope answer;
                        answer.kind = "ok";
                        answer.body = "{}";
                        done(answer);
                        return;
                    }
                    if (refuseHello && request.kind == "ui-hello") {
                        done(morph::wire::makeErr("unauthorized", request.callId));
                        return;
                    }
                    done(morph::wire::decode(_service->handle(request, *morph::session::allowAllAuthorizer())));
                },
            .serverEvents = true};
    }
    void disconnect() override {
        _workers.reset();
        _service.reset();
    }

private:
    std::shared_ptr<morph::ui::UiService> _service;
    std::unique_ptr<morph::exec::ThreadPoolExecutor> _workers;
};

}  // namespace

// Mutation: call the listeners before the ui-hello, or forward no events — the order or the last watch changes.
TEST_CASE("remote_source_rehellos_then_rewatches_on_reconnect", "[client][source][push]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend screens;
    ReconnectingSource source;
    ShellLog log;
    {
        auto shell = morph::client::mountShell(context, screens, openAndWait(context, source), source, log.options());
        REQUIRE(log.mounted == std::vector<std::string>{"probe.home"});
        REQUIRE(source.connectHook != nullptr);

        // A connect once the bundle loaded is a new connection: it negotiates events again, then the session
        // re-sends its whole watch set.
        source.kinds.clear();
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&] { return source.kinds.size() >= 2; }));
        // The hello goes first, then the watch. A client's other services may follow them.
        REQUIRE(source.kinds.size() >= 2);
        CHECK(source.kinds.at(0) == "ui-hello");
        CHECK(source.kinds.at(1) == "watch");
        CHECK(source.watchBodies.back() == R"({"records":[],"instances":[],"replace":true})");

        // A server event reaches the session: a resync answers with the whole watch set.
        source.kinds.clear();
        source.backend->deliverEvent({.topic = "resync", .payload = {"null"}});
        REQUIRE(pumpUntil(context.owner(), [&] { return !source.kinds.empty(); }));
        CHECK(source.kinds == std::vector<std::string>{"watch"});
        CHECK(log.problems.empty());
    }
    source.close();
}

// Mutations: the handshake's answer ignored (no second `ui-hello`); the listeners not called once it is accepted (no
// watch follows it); an earlier connection's wait kept (two `ui-hello`s after the second connect's one second).
TEST_CASE("remote_source_asks_again_when_a_reconnects_hello_is_refused", "[client][source][push]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend screens;
    ReconnectingSource source;
    ShellLog log;
    {
        auto shell = morph::client::mountShell(context, screens, openAndWait(context, source), source, log.options());
        REQUIRE(source.connectHook != nullptr);
        auto const hellos = [&] { return std::ranges::count(source.kinds, std::string{"ui-hello"}); };
        source.refuseHello = true;
        source.kinds.clear();
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&] { return hellos() == 1; }));
        context.clock().advance(std::chrono::milliseconds{1000});
        REQUIRE(pumpUntil(context.owner(), [&] { return hellos() == 2; }));
        context.clock().advance(std::chrono::milliseconds{1000});  // the second wait is two seconds
        CHECK(hellos() == 2);
        // Another connection starts over.
        (*source.connectHook)();
        REQUIRE(pumpUntil(context.owner(), [&] { return hellos() == 3; }));
        // Both connections told the listeners: a wait left here would count toward the answered handshake below.
        REQUIRE(
            pumpUntil(context.owner(), [&] { return std::ranges::count(source.kinds, std::string{"watch"}) == 2; }));
        source.refuseHello = false;
        source.kinds.clear();
        context.clock().advance(std::chrono::milliseconds{1000});
        REQUIRE(pumpUntil(context.owner(), [&] { return std::ranges::contains(source.kinds, std::string{"watch"}); }));
        CHECK(hellos() == 1);
        CHECK(source.kinds.front() == "ui-hello");
        context.clock().advance(std::chrono::milliseconds{60000});
        CHECK(hellos() == 1);
    }
    source.close();
}

// Mutation: run the connect listeners in the connect hook's own task, ahead of the bridge's reconnect handler — the
// mounted query refetches through the old connection's binding before the rebind.
TEST_CASE("remote_source_refetches_after_the_bridge_rebinds", "[client][source][push]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend screens;
    ReconnectingSource source;
    ShellLog log;
    {
        auto const shell =
            morph::client::mountShell(context, screens, openAndWait(context, source), source, log.options());
        REQUIRE(log.mounted == std::vector<std::string>{"probe.home"});
        REQUIRE(source.backend != nullptr);
        // The screen's query has run, through a bound private instance.
        REQUIRE(pumpUntil(context.owner(), [&] {
            auto const calls = source.backend->calls();
            return std::ranges::find(calls, "execute") != calls.end();
        }));

        source.backend->clearCalls();
        source.backend->reconnect();
        REQUIRE(pumpUntil(context.owner(), [&] {
            auto const calls = source.backend->calls();
            return std::ranges::find(calls, "execute") != calls.end();
        }));
        // The refetch waits for the new binding.
        auto const calls = source.backend->calls();
        REQUIRE_FALSE(calls.empty());
        CHECK(calls.front() == "bind");
        CHECK(log.problems.empty());
    }
    source.close();
}

// A sign-in while a mutation waits offline, crossed with who signs in: another principal, or the same one with a new
// token. Mutation: install the new session without telling the queue (the held call is sent as the new principal).
TEST_CASE("Source: a mutation held offline is refused once another principal signs in", "[client][source]") {
    for (bool const samePerson : {false, true}) {
        CAPTURE(samePerson);
        FakeAppContext context;
        ReconnectingSource source;
        REQUIRE(openAndWait(context, source).has_value());
        source.signIn("ada", "t-1", [](bool) {});
        source.backend->offline = true;

        std::string failure;
        auto const channel = source.dispatcher().bind("Probe_Model", morph::bridge::BindSharing::Private, "");
        channel
            ->execute("Probe_Login", "{}", morph::ui::CallOptions{.evaluate = false, .queueOffline = true, .stop = {}})
            .then([](std::string const&) {})
            .onError([&failure](std::exception_ptr const& error) { failure = morph::ui::detail::failureText(error); });
        REQUIRE(pumpUntil(context.owner(),
                          [&] { return std::ranges::contains(source.backend->calls(), std::string{"execute"}); }));
        bool signedIn = false;
        source.signIn(samePerson ? "ada" : "bob", "t-2", [&signedIn](bool) { signedIn = true; });
        REQUIRE(pumpUntil(context.owner(), [&] { return signedIn && (samePerson || !failure.empty()); }));
        CHECK(failure == (samePerson ? "" : "This change was made offline by another user, and was not sent."));
        source.close();
    }
}

// Mutation: ask for the schemas only when the bundle is loaded (a model whose request the drop lost has none until the
// next sign-in, and its forms stay empty).
TEST_CASE("Source: schemas a dropped connection lost are asked for again by the next connect", "[client][source]") {
    FakeAppContext context;
    ReconnectingSource source;
    source.namesModels = true;
    source.failing.insert("schemas");
    REQUIRE(openAndWait(context, source).has_value());
    auto const asked = [&] { return std::ranges::count(source.kinds, std::string{"schemas"}); };
    REQUIRE(asked() > 0);

    source.failing.clear();
    source.kinds.clear();
    (*source.connectHook)();
    REQUIRE(pumpUntil(context.owner(), [&] { return asked() > 0; }));
    // They have arrived, so another connect asks for none.
    source.kinds.clear();
    (*source.connectHook)();
    REQUIRE(pumpUntil(context.owner(), [&] { return std::ranges::contains(source.kinds, std::string{"ui-hello"}); }));
    static_cast<void>(pumpUntil(context.owner(), [] { return false; }, std::chrono::milliseconds{20}));
    CHECK(asked() == 0);
    source.close();
}

// Mutation: forget a session change whose reload failed (the next connect sends its handshake alone, and the old
// session's catalog stays).
TEST_CASE("Source: a sign-in whose reload failed is loaded by the next connect", "[client][source]") {
    FakeAppContext context;
    ReconnectingSource source;
    REQUIRE(openAndWait(context, source).has_value());
    std::vector<bool> outcomes;
    source.failing.insert("ui-hello");
    source.signIn("ada", "t-1", [&outcomes](bool loaded) { outcomes.push_back(loaded); });
    REQUIRE(pumpUntil(context.owner(), [&] { return !outcomes.empty(); }));
    CHECK(outcomes == std::vector<bool>{false});

    source.failing.clear();
    source.kinds.clear();
    (*source.connectHook)();
    REQUIRE(pumpUntil(context.owner(), [&] { return outcomes.size() == 2; }));
    CHECK(outcomes == std::vector<bool>{false, true});
    CHECK(std::ranges::contains(source.kinds, std::string{"ui-catalog"}));
    source.close();
}

// Mutations: send an ask while one is out (two requests); report an answer that never came (the callback runs).
TEST_CASE("Source: the permitted actions are asked for once at a time, and reported once they arrive",
          "[client][source]") {
    FakeAppContext context;
    ReconnectingSource source;
    REQUIRE(openAndWait(context, source).has_value());
    int told = 0;
    source.failing.insert("ui-catalog");
    source.kinds.clear();
    source.refreshPermitted([&told] { ++told; });
    REQUIRE(pumpUntil(context.owner(), [&] { return !source.kinds.empty(); }));
    static_cast<void>(pumpUntil(context.owner(), [] { return false; }, std::chrono::milliseconds{20}));
    CHECK(told == 0);

    // The failed ask does not stand in the way of the next one.
    source.failing.clear();
    source.refreshPermitted([&told] { ++told; });
    REQUIRE(pumpUntil(context.owner(), [&] { return told == 1; }));
    CHECK(source.kinds == std::vector<std::string>{"ui-catalog", "ui-catalog"});
    source.close();
}

// Mutation: install a poll's answer whatever session it was asked under (the changed documents are reported to the
// session that replaced it).
TEST_CASE("Source: a poll in flight across a sign-in reports nothing to the new session",
          "[client][source][dev-reload]") {
    bool const across = GENERATE(false, true);
    CAPTURE(across);
    FakeAppContext context;
    RedeployedSource source;
    REQUIRE(openAndWait(context, source).has_value());
    source.service = serving(kCounterEdited);
    source.holdHellos = true;
    int changed = 0;
    source.poll([&changed](std::vector<std::string> const&) { ++changed; });
    REQUIRE(pumpUntil(context.owner(), [&source] { return source.held.size() == 1; }));
    source.holdHellos = false;
    if (across) {
        bool reloaded = false;
        source.signIn("ada", "t-1", [&reloaded](bool) { reloaded = true; });
        REQUIRE(pumpUntil(context.owner(), [&] { return reloaded; }));
    }
    source.held.front()(morph::wire::decode(
        source.service->handle(source.heldRequests.front(), *morph::session::allowAllAuthorizer())));
    static_cast<void>(
        pumpUntil(context.owner(), [&] { return changed > 0; }, std::chrono::milliseconds{across ? 100 : 5000}));
    CHECK(changed == (across ? 0 : 1));
    source.close();
    source.held.clear();
}

TEST_CASE("makeLocalServer serves the application's catalog", "[client][local-server]") {
    morph::exec::ThreadPoolExecutor workers{2};
    auto const server = morph::client::makeLocalServer(probe::app(), workers);
    REQUIRE(server.has_value());
    morph::wire::Envelope catalog;
    catalog.kind = std::string{morph::ui::kCatalogKind};
    catalog.callId = 1;
    auto const reply = morph::wire::decode((*server)->handleInline(morph::wire::encode(catalog), 0));
    CHECK(reply.kind == "ok");
    CHECK(reply.body.contains("Probe_Answer"));
}

TEST_CASE("makeLocalServer refuses an application whose bundle does not build", "[client][local-server]") {
    morph::exec::ThreadPoolExecutor workers{1};
    morph::client::LocalApp const broken{
        .name = "broken",
        .bundle = [] -> std::expected<std::shared_ptr<morph::ui::ServedBundle const>, morph::ui::Refusal> {
            return std::unexpected(morph::ui::Refusal{.document = "broken.home", .path = "", .reason = "no view"});
        },
        .setUp = {},
    };
    auto const server = morph::client::makeLocalServer(broken, workers);
    REQUIRE_FALSE(server.has_value());
    CHECK_FALSE(server.error().empty());
}

namespace {

struct RefuseAll final : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return false;
    }
};

// Registers a Probe_Model and executes Probe_Answer on it through @p server; the execute's reply.
morph::wire::Envelope runAnswer(morph::backend::RemoteServer& server) {
    morph::wire::Envelope reg;
    reg.kind = "register";
    reg.callId = 1;
    reg.typeId = "Probe_Model";
    auto registered = morph::wire::decode(server.handleInline(morph::wire::encode(reg), 0));
    if (registered.kind != "ok") {
        return registered;
    }
    morph::wire::Envelope run;
    run.kind = "execute";
    run.callId = 2;
    run.modelId = registered.modelId;
    run.modelType = "Probe_Model";
    run.actionType = "Probe_Answer";
    run.body = "{}";
    auto const answer = std::make_shared<std::promise<std::string>>();
    auto future = answer->get_future();
    server.handle(morph::wire::encode(run), [answer](std::string reply) { answer->set_value(std::move(reply)); });
    if (future.wait_for(std::chrono::seconds{10}) != std::future_status::ready) {
        morph::wire::Envelope timeout;
        timeout.kind = "err";
        timeout.message = "no reply within 10 s";
        return timeout;
    }
    return morph::wire::decode(future.get());
}

}  // namespace

TEST_CASE("makeLocalServer checks requests with the application's serverAuthorizer", "[client][local-server]") {
    morph::exec::ThreadPoolExecutor workers{2};

    auto const open = probe::app();
    auto const allowed = morph::client::makeLocalServer(open, workers);
    REQUIRE(allowed.has_value());
    auto const answered = runAnswer(**allowed);
    INFO("allow-all reply: " << answered.kind << " " << answered.message);
    CHECK(answered.kind == "ok");
    CHECK(answered.body == "42");

    auto closed = probe::app();
    closed.serverAuthorizer = [] { return std::make_shared<RefuseAll>(); };
    auto const refusing = morph::client::makeLocalServer(closed, workers);
    REQUIRE(refusing.has_value());
    auto const refused = runAnswer(**refusing);
    INFO("refusing reply: " << refused.kind << " " << refused.message);
    CHECK(refused.kind == "err");
}

TEST_CASE(
    "ApplicationHost: fetchFile reads a filed file by reference, and refuses one over the cap or not a reference",
    "[client][source][files]") {
    FakeAppContext context;
    LocalSource source{probe::app(), LocalSetup{}};
    REQUIRE(openAndWait(context, source).has_value());
    auto const files = source.files();
    REQUIRE(files.has_value());
    std::string const bytes(5000, 'q');
    std::optional<std::expected<std::string, std::string>> filed;
    files->upload(morph::ui::FileInfo{.name = "page.png", .type = "image/png", .size = 0}, bytes, "Probe_Model",
                  "Probe_Attach", {},
                  [&filed](std::expected<std::string, std::string> done) { filed = std::move(done); });
    REQUIRE(pumpUntil(context.owner(), [&filed] { return filed.has_value(); }));
    REQUIRE(filed->has_value());

    morph::client::ApplicationHost host{
        source, &morph::client::defaultSignIn, {}, [](morph::client::SignedIn const&) {}, [] {}};
    auto const fetch = [&](morph::ui::Value const& file, std::size_t cap) {
        std::optional<std::expected<morph::ui::InlineFile, std::string>> result;
        bool const taken = host.fetchFile(
            file, cap, [&result](std::expected<morph::ui::InlineFile, std::string> got) { result = std::move(got); });
        REQUIRE(taken);
        REQUIRE(pumpUntil(context.owner(), [&result] { return result.has_value(); }));
        return *std::move(result);
    };
    auto const got = fetch(morph::ui::Value{**filed}, std::size_t{1024} * 1024);
    REQUIRE(got.has_value());
    CHECK(got->bytes == bytes);
    CHECK(got->name == "page.png");
    CHECK(got->mediaType == "image/png");

    auto const refused = fetch(morph::ui::Value{**filed}, 1000);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == "the file is 5000 bytes, over the 1000-byte limit");
    auto const missing = fetch(morph::ui::Value{"file:00000000000000000000000000000000"}, 1024);
    CHECK_FALSE(missing.has_value());

    // Not a reference: the host cannot say, so it does not take the request.
    CHECK_FALSE(host.fetchFile(morph::ui::Value{}, 1024, [](std::expected<morph::ui::InlineFile, std::string>) {}));
    source.close();
}

namespace {

/// A table over `Paged_List`, whose schema the registry's catalog gives a query member marked `x-table` and the
/// client, whose process registers no `Paged_Model`, gives none.
constexpr std::string_view kPaged =
    R"({"vocab":"ui/1","id":"paged","models":{"pages":{"type":"Paged_Model"}},)"
    R"("view":{"kind":"table","id":"list","model":"pages","action":"Paged_List","key":{"row":"id"},)"
    R"("columns":[{"id":"id"},{"id":"name"}]}})";

/// The registry's catalog for `kPaged`: `Paged_List` of `Paged_Model`, with a query member marked `x-table`.
morph::ui::Catalog pagedCatalog() {
    morph::ui::Catalog catalog;
    catalog.model = [](std::string_view typeId) -> std::optional<morph::ui::ModelInfo> {
        return typeId == "Paged_Model" ? std::optional<morph::ui::ModelInfo>{morph::ui::ModelInfo{}} : std::nullopt;
    };
    catalog.action = [](std::string_view actionId) -> std::optional<morph::ui::ActionInfo> {
        if (actionId != "Paged_List") {
            return std::nullopt;
        }
        morph::ui::ActionInfo info;
        info.modelType = "Paged_Model";
        return info;
    };
    catalog.schema = [](std::string_view actionId) -> std::optional<std::string> {
        if (actionId != "Paged_List") {
            return std::nullopt;
        }
        return std::string{R"({"type":"object","properties":{"query":{"type":"object","x-table":true}}})"};
    };
    return catalog;
}

/// `kPaged` beside `probe.other`, registered against `pagedCatalog`.
std::expected<std::shared_ptr<morph::ui::ServedBundle const>, morph::ui::Refusal> pagedBundle() {
    morph::ui::UiRegistry served{morph::ui::ApplicationInfo{.id = "probe", .version = "1"}, pagedCatalog()};
    for (auto const& [screenId, text] : {std::pair{"paged", kPaged}, std::pair{"probe.other", probe::kOther}}) {
        morph::ui::CatalogEntry entry;
        entry.id = screenId;
        if (auto added = served.addScreen(std::move(entry), std::string{text}); !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return served.build();
}

}  // namespace

// Spec rule: an in-process source takes the document its registry loaded when loading the text against the client's
// catalog would repeat that load, and the client's catalog answers an action's schema as the registration's facts
// do, byte for byte. Mutation: in Source::documents, never ask inProcessBundle (the document is loaded again, so it
// is not the bundle's); in author::detail::actionSchema, read `forms::schemaJson<Action>()` instead of the action's
// description (the two schemas differ).
TEST_CASE("LocalSource: a screen whose registry load would repeat is taken, not loaded again", "[client][source]") {
    std::shared_ptr<morph::ui::ServedBundle const> served;
    auto const bundle =
        [&served]() -> std::expected<std::shared_ptr<morph::ui::ServedBundle const>, morph::ui::Refusal> {
        morph::ui::UiRegistry registry{morph::ui::ApplicationInfo{.id = "probe", .version = "1"},
                                       probe::homeFacts().catalog()};
        morph::ui::CatalogEntry entry;
        entry.id = "probe.home";
        if (auto added = registry.addScreen(std::move(entry), std::string{probe::kHome}); !added) {
            return std::unexpected(std::move(added.error()));
        }
        auto built = registry.build();
        if (built) {
            served = *built;
        }
        return built;
    };
    FakeAppContext context;
    LocalSource source{morph::client::LocalApp{.name = "probe", .bundle = bundle, .setUp = {}, .serverAuthorizer = {}},
                       LocalSetup{}};
    REQUIRE(openAndWait(context, source).has_value());
    REQUIRE(served != nullptr);
    REQUIRE(served->screens.size() == 1U);
    std::shared_ptr<morph::ui::Document const> const kept = served->screens.front().document;
    REQUIRE(kept != nullptr);
    std::shared_ptr<morph::ui::Document const> const mounted = source.documents()("probe.home");
    CHECK(mounted == kept);

    // What the registration's facts answer for an action's schema is what the client is answered.
    std::optional<std::string> const registered = probe::homeFacts().catalog().schema("Probe_Search");
    REQUIRE(registered.has_value());
    CHECK(source.catalog().schema("Probe_Search") == registered);
    source.close();
}

// Spec rule: a document the registry loaded is mounted only when the client's catalog answers as the registry's did,
// so a schema rule the mount enforces still refuses a screen the registry's catalog let through. Mutation: in
// servedDocument, answer the kept document without asking loadRepeats (the table is mounted and nothing reported).
TEST_CASE("Client shell: a screen whose schema the client answers otherwise is loaded again and refused at mount",
          "[client][shell]") {
    FakeAppContext context;
    morph::ui::testing::RecordingBackend backend;
    LocalSource source{
        morph::client::LocalApp{.name = "probe", .bundle = &pagedBundle, .setUp = {}, .serverAuthorizer = {}},
        LocalSetup{}};
    ShellLog log;
    {
        auto shell = morph::client::mountShell(context, backend, openAndWait(context, source), source, log.options());
        CHECK(log.mounted == std::vector<std::string>{"probe.other"});
        CHECK(std::ranges::any_of(log.problems, [](std::string const& problem) {
            return problem.contains("a table over an action needs a query member marked x-table");
        }));
    }
    std::vector<morph::ui::Refusal> refused;
    CHECK(source.documents([&refused](morph::ui::Refusal const& refusal) { refused.push_back(refusal); })("paged") ==
          nullptr);
    CHECK(refused.size() == 1U);
    source.close();
}
