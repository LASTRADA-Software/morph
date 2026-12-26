// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <exception>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/registry.hpp>
#include <morph/forms/sections.hpp>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "test_support.hpp"

// ---------------------------------------------------------------------------
// Fixture: two independent sections of one screen -- a profile block and a
// preferences block. Neither is a step of the other. Editing them in either
// order is the whole point of SectionSet, and is what FlowSession refuses.
// ---------------------------------------------------------------------------

namespace {
/// Records which actions the model actually executed, in order.
struct SecRecorder {
    std::mutex mtx;
    std::vector<std::string> fired;

    void record(std::string what) {
        std::scoped_lock const lock{mtx};
        fired.push_back(std::move(what));
    }
    void clear() {
        std::scoped_lock const lock{mtx};
        fired.clear();
    }
    [[nodiscard]] std::vector<std::string> snapshot() {
        std::scoped_lock const lock{mtx};
        return fired;
    }
};
SecRecorder& recorder() {
    static SecRecorder inst;
    return inst;
}
}  // namespace

struct SecProfile {
    std::string name;
    [[nodiscard]] bool validate() const { return !name.empty(); }
};
struct SecProfileResult {
    std::int64_t id = 0;
};

struct SecPrefs {
    std::int64_t profileId = 0;
    std::string theme;
    [[nodiscard]] bool validate() const { return !theme.empty(); }
};
struct SecPrefsResult {
    std::string summary;
};

struct SecExplodes {
    std::string label;
    [[nodiscard]] bool validate() const { return !label.empty(); }
};
struct SecExplodesResult {
    std::int64_t id = 0;
};

// A section whose model call blocks until the test releases it, so a dispatch
// can be held genuinely in flight across the SectionSet's destruction. Both
// flags are function-local statics for the same reason as the recorder: the
// model's execute() and the test body both need them, and SecModel is
// stateless. Mirrors test_flows_apps.cpp's FlowStepSlow.
namespace {
std::atomic<bool>& secSlowStarted() {
    static std::atomic<bool> flag{false};
    return flag;
}
std::atomic<bool>& secSlowRelease() {
    static std::atomic<bool> flag{false};
    return flag;
}
}  // namespace

struct SecSlow {
    std::string label;
    [[nodiscard]] bool validate() const { return !label.empty(); }
};
struct SecSlowResult {
    std::int64_t id = 0;
};

struct SecModel {
    SecProfileResult execute(const SecProfile& action) {
        recorder().record("SectionsTest_Profile");
        return {.id = static_cast<std::int64_t>(action.name.size())};
    }
    SecPrefsResult execute(const SecPrefs& action) {
        recorder().record("SectionsTest_Prefs");
        return {.summary = action.theme};
    }
    SecExplodesResult execute(const SecExplodes&) {
        recorder().record("SectionsTest_Explodes");
        throw std::runtime_error{"section boom"};
    }
    static SecSlowResult execute(const SecSlow& /*action*/) {
        secSlowStarted().store(true, std::memory_order_relaxed);
        while (!secSlowRelease().load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        throw std::runtime_error{"late section boom"};
    }
};

BRIDGE_REGISTER_MODEL(SecModel, "SectionsTest_Model")
BRIDGE_REGISTER_ACTION(SecModel, SecProfile, "SectionsTest_Profile")
BRIDGE_REGISTER_ACTION(SecModel, SecPrefs, "SectionsTest_Prefs")
BRIDGE_REGISTER_ACTION(SecModel, SecExplodes, "SectionsTest_Explodes")
BRIDGE_REGISTER_ACTION(SecModel, SecSlow, "SectionsTest_Slow")

using ProfileSection = morph::forms::Section<SecProfile, "Profile">;
using PrefsSection =
    morph::forms::Section<SecPrefs, "Preferences", morph::forms::Bind<"profileId", "SectionsTest_Profile.id">>;
using ExplodesSection = morph::forms::Section<SecExplodes, "Explodes">;
using SlowSection = morph::forms::Section<SecSlow, "Slow">;

using DemoGroup = morph::forms::SectionGroup<"Account settings", ProfileSection, PrefsSection>;
BRIDGE_REGISTER_SECTION_GROUP(DemoGroup, "SectionsTest_DemoGroup")

// Delivers every queued completion on the *test* thread and returns how many ran.
//
// SectionSet's callbacks are gated on a CallbackScope, which by contract does
// not wait for a callback already past its token check (callback_scope.md).
// Polling a published value is not enough to know one has finished: captureResult
// makes its first key visible through resolved() while it is still writing the
// rest, so a test that waits on resolved() and then leaves scope can destroy the
// set underneath its own completion. That is a real use-after-free -- it
// segfaulted on Windows CI and TSan reproduces it about once in fifteen runs.
//
// Draining on the test thread removes the race rather than narrowing it: the
// thread that delivers the callback is the thread that destroys the set, which
// is exactly the case CallbackScope's guarantee covers.
namespace {
std::size_t drain(morph::testing::StepExecutor& exec) {
    REQUIRE(morph::testing::waitUntil([&exec] { return exec.pending() > 0; }));
    std::size_t ran = exec.runAll();
    // A completion can post follow-up work; keep going while more arrives.
    while (morph::testing::waitUntil([&exec] { return exec.pending() > 0; },
                                     morph::testing::WaitBudget{std::chrono::milliseconds{50}})) {
        ran += exec.runAll();
    }
    return ran;
}

// Delivers queued completions on the test thread until @p done holds. Work
// reaches the callback executor before the pool has run a failing action, so
// drain can stop waiting before the failure exists: its 50 ms grace for
// follow-up work bounds nothing about how long the action takes. A check on a
// failure's outcome waits for that outcome instead.
template <typename Done>
void drainUntil(morph::testing::StepExecutor& exec, Done done) {
    REQUIRE(morph::testing::waitUntil([&exec, &done] {
        exec.runAll();
        return done();
    }));
    exec.runAll();
}
}  // namespace

TEST_CASE("sectionGroupSchemaJson carries each section's title, action and binds", "[sections]") {
    auto const json = morph::forms::sectionGroupSchemaJson<DemoGroup>();
    REQUIRE_FALSE(json.empty());

    glz::generic_u64 dom{};
    REQUIRE_FALSE(glz::read_json(dom, json));

    CHECK(json.contains(R"("s-id":"SectionsTest_DemoGroup")"));
    CHECK(json.contains(R"("s-title":"Account settings")"));
    CHECK(json.contains(R"("action":"SectionsTest_Profile")"));
    CHECK(json.contains(R"("title":"Profile")"));
    CHECK(json.contains(R"("action":"SectionsTest_Prefs")"));
    CHECK(json.contains(R"("prefill":{"profileId":"SectionsTest_Profile.id"})"));

    // A section with no Bind carries no prefill key at all, rather than an
    // empty object a renderer would have to special-case.
    auto const& sections = dom["s-sections"].get_array();
    REQUIRE(sections.size() == 2);
    CHECK_FALSE(sections[0].contains("prefill"));

    // No order is implied: a section carries no index field, because a renderer
    // chooses its own arrangement and an emitted position would suggest a
    // sequence a SectionSet does not have.
    CHECK_FALSE(sections[0].contains("index"));
    CHECK_FALSE(sections[1].contains("index"));
}

// ---------------------------------------------------------------------------
// Each case builds its own bridge/handler/section set: a SectionSet holds no
// global state, and a shared one would let a late dispatch from a previous case
// land in this one's recorder.
// ---------------------------------------------------------------------------

TEST_CASE("SectionSet: sections fire independently, in any order", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};
    morph::forms::SectionSet<SecModel, ProfileSection, PrefsSection> sections{handler};

    recorder().clear();

    // Edit the SECOND section first. Under FlowSession this throws
    // std::logic_error -- "field belongs to an action that is not the current
    // step" -- which is exactly the gap this layer exists to close.
    sections.set<&SecPrefs::theme>("dark");
    drain(cbExec);

    // Then the first. Both fire; neither was ever "current".
    sections.set<&SecProfile::name>("ada");
    drain(cbExec);

    auto const fired = recorder().snapshot();
    REQUIRE(fired.size() == 2);
    CHECK(fired[0] == "SectionsTest_Prefs");
    CHECK(fired[1] == "SectionsTest_Profile");
    CHECK(sections.resolved("SectionsTest_Prefs.summary").has_value());
    CHECK(sections.resolved("SectionsTest_Profile.id").has_value());
}

TEST_CASE("SectionSet: a not-ready draft is not sent at all", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};

    // The gate is observed through onError, not through the recorder. The
    // bridge enforces ActionValidator on its own dispatch path (bridge.hpp),
    // so an ungated draft would never reach SecModel::execute either -- it
    // would come back as a validation failure. A round trip that can only fail
    // is the cost this gate exists to avoid, and the error callback is where
    // that cost is visible.
    std::atomic<int> errors{0};
    morph::forms::SectionSet<SecModel, ProfileSection, PrefsSection> sections{
        handler, [&errors](const std::exception_ptr&) { errors.fetch_add(1); }};

    // The handler's bind settled while it was constructed, and that settle
    // posted its delivery here; run it, so what is queued below is only what
    // the draft sends.
    drain(cbExec);
    recorder().clear();

    // SecPrefs::validate() requires a non-empty theme; profileId alone is not ready.
    sections.set<&SecPrefs::profileId>(7);
    CHECK(cbExec.pending() == 0);
    CHECK(cbExec.runAll() == 0);
    CHECK(errors.load() == 0);

    // Completing it dispatches, carrying the field set earlier, and succeeds.
    // Waiting on the capture rather than on the recorder: the recorder is
    // written inside execute(), which runs before the completion that captures.
    sections.set<&SecPrefs::theme>("light");
    drain(cbExec);
    CHECK(sections.resolved("SectionsTest_Prefs.summary").has_value());
    CHECK(recorder().snapshot().size() == 1);
    CHECK(errors.load() == 0);
    CHECK(sections.resolved("SectionsTest_Prefs.profileId") == std::string{"7"});
}

TEST_CASE("SectionSet: an already-fired section fires again on the next edit", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};
    morph::forms::SectionSet<SecModel, ProfileSection, PrefsSection> sections{handler};

    recorder().clear();
    sections.set<&SecProfile::name>("ada");
    drain(cbExec);
    REQUIRE(recorder().snapshot().size() == 1);

    // No latch: the draft is still ready, so it dispatches again. Matching
    // FlowSession, which also re-fires a ready step on every set<>.
    sections.set<&SecProfile::name>("grace");
    drain(cbExec);
    CHECK(recorder().snapshot().size() == 2);
    // The second dispatch really carried the new value, not a replay of the first.
    CHECK(sections.resolved("SectionsTest_Profile.name") == std::string{R"("grace")"});
}

TEST_CASE("SectionSet: reset clears one section and leaves the others intact", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};
    morph::forms::SectionSet<SecModel, ProfileSection, PrefsSection> sections{handler};

    recorder().clear();
    sections.set<&SecPrefs::profileId>(42);  // not ready: no theme yet
    sections.set<&SecProfile::name>("ada");  // ready: fires

    CHECK(sections.draft<SecPrefs>().profileId == 42);
    CHECK(sections.draft<SecProfile>().name == "ada");

    sections.reset<SecPrefs>();

    CHECK(sections.draft<SecPrefs>().profileId == 0);
    // Per-section isolation is the point: resetting one editor must not wipe
    // what the user typed into another.
    CHECK(sections.draft<SecProfile>().name == "ada");

    // The profile dispatch above is still outstanding; let it land before the
    // set is destroyed.
    drain(cbExec);
}

TEST_CASE("SectionSet: a fired section's fields are resolvable; an unfired one is not", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};
    morph::forms::SectionSet<SecModel, ProfileSection, PrefsSection> sections{handler};

    recorder().clear();
    sections.set<&SecProfile::name>("ada");
    drain(cbExec);

    // The result's field: SecProfileResult::id == name.size() == 3.
    CHECK(sections.resolved("SectionsTest_Profile.id") == std::string{"3"});
    // The submitted draft's field is captured too, JSON-encoded.
    CHECK(sections.resolved("SectionsTest_Profile.name") == std::string{R"("ada")"});

    // Both halves matter. Without these an implementation that returned a value
    // for every path would still pass the checks above.
    CHECK_FALSE(sections.resolved("SectionsTest_Prefs.summary").has_value());
    CHECK_FALSE(sections.resolved("SectionsTest_Profile.nosuchfield").has_value());
}

TEST_CASE("SectionSet: a failing dispatch reaches the onError callback", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};

    std::atomic<int> errors{0};
    morph::forms::SectionSet<SecModel, ProfileSection, ExplodesSection> sections{
        handler, [&errors](const std::exception_ptr&) { errors.fetch_add(1); }};

    recorder().clear();
    sections.set<&SecExplodes::label>("boom");
    drainUntil(cbExec, [&errors] { return errors.load() != 0; });
    CHECK(errors.load() == 1);

    // A section that succeeds does not route to onError, so the count above is
    // the failure and not merely "some callback ran".
    sections.set<&SecProfile::name>("ada");
    drain(cbExec);
    CHECK(sections.resolved("SectionsTest_Profile.id").has_value());
    CHECK(errors.load() == 1);
}

// Mutation: call the member itself: what the callback captured ends with the set, while the callback still runs.
TEST_CASE("SectionSet: an onError that destroys the set keeps its captures until it returns", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};

    using Sections = morph::forms::SectionSet<SecModel, ProfileSection, ExplodesSection>;
    std::optional<Sections> sections;
    std::atomic<int> errors{0};
    bool held = false;
    auto token = std::make_shared<int>(1);
    std::weak_ptr<int> const watched = token;
    sections.emplace(handler, [&sections, &errors, &held, &watched, token](const std::exception_ptr&) {
        // Read before the set goes: without a copy of the callback these captures go with it.
        std::atomic<int>& count = errors;
        bool& out = held;
        std::weak_ptr<int> const& seen = watched;
        sections.reset();
        out = !seen.expired();
        count.fetch_add(1);
    });
    token.reset();
    recorder().clear();
    sections->set<&SecExplodes::label>("boom");
    drainUntil(cbExec, [&errors] { return errors.load() != 0; });
    REQUIRE(errors.load() == 1);
    CHECK_FALSE(sections.has_value());
    CHECK(held);
}

TEST_CASE("SectionSet: an unhandled failure logs instead of escaping", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};

    // Capture the log rather than only asserting nothing threw: the logged
    // line is also the signal that the error continuation has finished, which
    // is what lets the set be destroyed safely at the end of this case.
    std::atomic<bool> logged{false};
    morph::log::ScopedLoggerOverride const logGuard{[&logged](morph::log::LogLevel, std::string_view msg) {
        if (msg.contains("SectionsTest_Explodes")) {
            logged.store(true);
        }
    }};

    {
        // No onError: the failure has nowhere to go but the log. It must not
        // propagate out of the completion and take the executor thread down.
        morph::forms::SectionSet<SecModel, ProfileSection, ExplodesSection> sections{handler};

        recorder().clear();
        REQUIRE_NOTHROW(sections.set<&SecExplodes::label>("boom"));
        REQUIRE_NOTHROW(drainUntil(cbExec, [&logged] { return logged.load(); }));
        CHECK(logged.load());

        // The set survives its own failed section: an unrelated one still works.
        sections.set<&SecProfile::name>("ada");
        drain(cbExec);
        CHECK(sections.resolved("SectionsTest_Profile.id").has_value());
    }
}

TEST_CASE("SectionSet: destroying it with a dispatch in flight delivers nothing", "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};

    secSlowStarted().store(false);
    secSlowRelease().store(false);

    std::atomic<int> errors{0};
    {
        morph::forms::SectionSet<SecModel, ProfileSection, SlowSection> sections{
            handler, [&errors](const std::exception_ptr&) { errors.fetch_add(1); }};
        sections.set<&SecSlow::label>("held");
        // Wait until the model call is genuinely inside execute() before
        // leaving the scope. Without this the dispatch would usually finish
        // first and the destructor would race nothing at all.
        REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [] { return secSlowStarted().load(); }));
    }

    // The set is gone; only now does the model return (by throwing). Its error
    // continuation resolves against an object that no longer exists, and must
    // find the callback scope stopped and do nothing.
    secSlowRelease().store(true);
    CHECK(morph::testing::pumpOwnerUntil(
              cbExec, [&errors] { return errors.load() != 0; },
              morph::testing::WaitBudget{std::chrono::milliseconds{500}}) == false);
    CHECK(errors.load() == 0);
}

TEST_CASE("SectionSet: what is recorded is the draft that was sent, not the one held when the reply lands",
          "[sections]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::testing::StepExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};
    morph::bridge::BridgeHandler<SecModel> handler{bridge, &cbExec};
    morph::forms::SectionSet<SecModel, ProfileSection, PrefsSection> sections{handler};

    recorder().clear();
    sections.set<&SecProfile::name>("ada");
    // Reset while the dispatch is in flight: its reply is delivered only by the drain below.
    sections.reset<SecProfile>();
    REQUIRE(sections.draft<SecProfile>().name.empty());
    drain(cbExec);
    CHECK(sections.resolved("SectionsTest_Profile.name") == std::string{R"("ada")"});
    CHECK(sections.resolved("SectionsTest_Profile.id") == std::string{"3"});
}
