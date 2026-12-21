// SPDX-License-Identifier: Apache-2.0

// The saved views of a table against a store that answers as a script says: what each failure of loading and saving
// reports, and which default view a mount starts from.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/executor.hpp>
#include <morph/table/sort.hpp>
#include <morph/table/state_store.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <morph/ui/table_state.hpp>
#include <morph/ui/table_views.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_table_support.hpp"

namespace {

namespace table = morph::table;
using namespace std::chrono_literals;
using morph::ui::TableStates;
using morph::ui::TableViews;
using morph::ui::testing::LoggedLines;
using morph::ui::testing::storeExecutor;
using morph::ui::testing::TableHarness;

/// What one call of the store answers: a result, or a failure.
struct Reply {
    table::SaveResult result;
    std::exception_ptr failure;
};

/// A store whose loads and saves answer as the test scripted them.
class ScriptStore final : public table::ITableStateStore {
public:
    explicit ScriptStore(morph::exec::IExecutor& executor, bool sharing) : _executor{&executor}, _sharing{sharing} {}

    /// Delivers every later answer on @p executor.
    void deliverOn(morph::exec::IExecutor& executor) { _executor = &executor; }

    [[nodiscard]] morph::async::Completion<std::optional<table::StoredTableState>> load(
        table::TableStateKey const& key) override {
        auto [completion, promise] =
            morph::async::Completion<std::optional<table::StoredTableState>>::makeSettleable(_executor);
        ++loads;
        if (std::exchange(throwNextLoad, false)) {
            throw std::runtime_error{"the store is closed"};
        }
        if (!loadReplies.empty()) {
            promise.resolve(std::move(loadReplies.front()));
            loadReplies.pop_front();
        } else if (auto const failing = loadFailures.find(key.part); failing != loadFailures.end()) {
            promise.reject(failing->second);
        } else if (auto const found = stored.find(key.part); found != stored.end()) {
            promise.resolve(found->second);
        } else {
            promise.resolve(std::nullopt);
        }
        return std::move(completion);
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an override of the store interface; the types are fixed.
    [[nodiscard]] morph::async::Completion<table::SaveResult> save(table::TableStateKey const& key, std::string json,
                                                                   std::string expected = {}) override {
        savedExpected.push_back(std::move(expected));
        static_cast<void>(key);
        static_cast<void>(json);
        return answer();
    }

    [[nodiscard]] morph::async::Completion<bool> remove(table::TableStateKey const& /*key*/) override {
        auto [completion, promise] = morph::async::Completion<bool>::makeSettleable(_executor);
        promise.resolve(false);
        return std::move(completion);
    }

    [[nodiscard]] bool shares() const override { return _sharing; }

    [[nodiscard]] morph::async::Completion<table::SaveResult> publish(table::TableStateKey const& /*key*/,
                                                                      table::ViewOperation const& /*operation*/,
                                                                      std::string expected) override {
        savedExpected.push_back(std::move(expected));
        return answer();
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): a test double the test steers directly.
    std::map<std::string, std::optional<table::StoredTableState>> stored;
    std::map<std::string, std::exception_ptr> loadFailures;
    std::deque<Reply> replies;
    /// What the next loads answer, before `stored` is consulted.
    std::deque<std::optional<table::StoredTableState>> loadReplies;
    std::vector<std::string> savedExpected;
    int loads = 0;
    bool throwNextLoad = false;
    /// Saves and publishes answered before one throws; negative for none.
    int answersBeforeThrow = -1;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    morph::async::Completion<table::SaveResult> answer() {
        if (answersBeforeThrow == 0) {
            answersBeforeThrow = -1;
            throw std::runtime_error{"the store is full"};
        }
        --answersBeforeThrow;
        auto [completion, promise] = morph::async::Completion<table::SaveResult>::makeSettleable(_executor);
        Reply reply{.result = {.outcome = table::SaveOutcome::Saved, .revision = "r", .reason = {}}, .failure = {}};
        if (!replies.empty()) {
            reply = std::move(replies.front());
            replies.pop_front();
        }
        if (reply.failure) {
            promise.reject(reply.failure);
        } else {
            promise.resolve(reply.result);
        }
        return std::move(completion);
    }

    morph::exec::IExecutor* _executor;
    bool _sharing;
};

table::TableStateKey keyOfTable() {
    return table::TableStateKey{.application = "lims",
                                .model = "Lims_SampleModel",
                                .table = "samples",
                                .qualifier = "samples",
                                .part = "state"};
}

table::SavedView viewNamed(std::string name) {
    return table::SavedView{.name = std::move(name),
                            .layout = {},
                            .sort = {table::SortKey{.column = "name", .dir = table::SortDirection::Ascending}},
                            .filters = {}};
}

/// A window of a session over a script store: its views go through the session's table states, which word a failure
/// as the session's tables show it.
struct Window {
    explicit Window(bool sharing)
        : store{std::make_shared<ScriptStore>(storeExecutor(), sharing)},
          fixture{store},
          views{*fixture.session.tableStates(), keyOfTable(), fixture.owner} {
        // The session's table states and its views take the store's answers on the owner, as a session's store
        // delivers them. The store is built before the session, and so before its owner, so it is pointed there now.
        store->deliverOn(fixture.owner);
    }

    template <typename T>
    T settle(morph::async::Completion<T> completion) {
        std::optional<T> value;
        completion.then([&value](T const& got) { value = got; });
        fixture.settle();
        REQUIRE(value.has_value());
        return std::move(*value);
    }

    std::shared_ptr<ScriptStore> store;
    TableHarness fixture;
    TableViews views;
};

/// What a person reads for a failure that is not a refusal, with no catalogue entry for it.
constexpr std::string_view kSentence = "This could not be completed.";

std::string sentenceAfter(std::string_view prefix) { return std::string{prefix} + ": " + std::string{kSentence}; }

std::string errorOf(TableViews::Result const& result) {
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

}  // namespace

// Spec rule (refusals.md): a person never reads the text of a failure that is not a refusal; it is logged at warning
// level, and a refusal keeps its own text. Mutation: `reasonOf` answering `what()` whatever the table states word.
TEST_CASE("covi views: a load that fails says why in words a person may read, the first failing part's winning",
          "[covi][ui][table][state]") {
    morph::model::ActionRefusal const refusal{"lims.views.closed", {}, "the archive is read-only"};
    struct Case {
        char const* what;
        bool sharing;
        std::exception_ptr own;
        std::exception_ptr shared;
        std::string expected;
        std::string logged;
    };
    std::string const prefix = "The saved views could not be loaded";
    for (Case const& item : std::vector<Case>{
             {.what = "a store failure with a reason",
              .sharing = false,
              .own = std::make_exception_ptr(std::runtime_error{"disk gone"}),
              .shared = {},
              .expected = sentenceAfter(prefix),
              .logged = "disk gone"},
             {.what = "a failure that is not a std::exception",
              .sharing = false,
              .own = std::make_exception_ptr(7),
              .shared = {},
              .expected = sentenceAfter(prefix),
              .logged = "unknown error"},
             {.what = "both parts failing keep the first",
              .sharing = true,
              .own = std::make_exception_ptr(refusal),
              .shared = std::make_exception_ptr(std::runtime_error{"shared gone"}),
              .expected = prefix + ": the archive is read-only",
              .logged = "shared gone"},
             {.what = "only the shared part failing",
              .sharing = true,
              .own = {},
              .shared = std::make_exception_ptr(std::runtime_error{"shared gone"}),
              .expected = sentenceAfter(prefix),
              .logged = "shared gone"},
             {.what = "a refusal keeps its text",
              .sharing = false,
              .own = std::make_exception_ptr(refusal),
              .shared = {},
              .expected = prefix + ": the archive is read-only",
              .logged = {}},
         }) {
        INFO(item.what);
        LoggedLines const log;
        Window w{item.sharing};
        if (item.own) {
            w.store->loadFailures.insert_or_assign("views", item.own);
        }
        if (item.shared) {
            w.store->loadFailures.insert_or_assign("shared", item.shared);
        }
        CHECK(errorOf(w.settle(w.views.load())) == item.expected);
        CHECK_FALSE(log.hold("the archive is read-only"));  // a refusal is an answer, not a fault
        if (!item.logged.empty()) {
            CHECK(log.hold(item.logged));
        }
    }
}

// Spec rule (refusals.md): table states built outside a session, with no `wordFailures`, leave the failure's text to
// their host, and saved views over them carry it.
TEST_CASE("covi views: over table states a host built, a failure keeps its own text", "[covi][ui][table][state]") {
    morph::ui::testing::RowsFixture fixture;
    auto const store = std::make_shared<ScriptStore>(fixture.owner, false);
    TableStates states{store, fixture.owner, &fixture.scheduler, 500ms};
    TableViews views{states, keyOfTable(), fixture.owner};
    store->loadFailures.insert_or_assign("views", std::make_exception_ptr(std::runtime_error{"disk gone"}));
    std::optional<TableViews::Result> loaded;
    views.load().then([&loaded](TableViews::Result const& got) { loaded = got; });
    fixture.settle();
    REQUIRE(loaded.has_value());
    CHECK(errorOf(*loaded) == "The saved views could not be loaded: disk gone");
    store->loadFailures.clear();
    store->replies.push_back(Reply{.result = {}, .failure = std::make_exception_ptr(std::runtime_error{"offline"})});
    std::optional<TableViews::Result> saved;
    views.change(table::AddView{viewNamed("A")}).then([&saved](TableViews::Result const& got) { saved = got; });
    fixture.settle();
    REQUIRE(saved.has_value());
    CHECK(errorOf(*saved) == "Views could not be saved: offline");
}

TEST_CASE("covi views: stored views that do not read fail the load and name what could not be read",
          "[covi][ui][table][state]") {
    Window w{false};
    w.store->stored.insert_or_assign("views", table::StoredTableState{.json = "not json", .revision = "1"});
    std::string const text = errorOf(w.settle(w.views.load()));
    CHECK(text.starts_with("The saved views could not be read: "));
}

TEST_CASE("covi views: a save the store refuses says so, with its reason when it gave one",
          "[covi][ui][table][state]") {
    struct Case {
        char const* what;
        bool shared;
        std::string reason;
        std::string expected;
    };
    for (Case const& item : std::vector<Case>{
             {.what = "own, no reason", .shared = false, .reason = "", .expected = "Views could not be saved"},
             {.what = "own, a reason",
              .shared = false,
              .reason = "quota",
              .expected = "Views could not be saved: quota"},
             {.what = "shared, no reason",
              .shared = true,
              .reason = "",
              .expected = "This view could not be published"},
             {.what = "shared, a reason",
              .shared = true,
              .reason = "quota",
              .expected = "This view could not be published: quota"},
         }) {
        INFO(item.what);
        Window w{true};
        REQUIRE(w.settle(w.views.load()).has_value());
        w.store->replies.push_back(Reply{
            .result = {.outcome = table::SaveOutcome::Refused, .revision = {}, .reason = item.reason}, .failure = {}});
        auto const result = item.shared ? w.settle(w.views.publish(table::AddView{viewNamed("A")}))
                                        : w.settle(w.views.change(table::AddView{viewNamed("A")}));
        CHECK(errorOf(result) == item.expected);
        CHECK(w.views.own().views.empty());
        CHECK(w.views.shared().views.empty());
    }
}

// Spec rule (refusals.md), for a save and a publish. Mutation: `reasonOf` answering `what()` whatever the table states
// word.
TEST_CASE("covi views: a save that fails with an exception says so in words a person may read, the text logged",
          "[covi][ui][table][state]") {
    for (bool const shared : {false, true}) {
        INFO(shared);
        std::string const prefix = shared ? "This view could not be published" : "Views could not be saved";
        LoggedLines const log;
        Window w{true};
        REQUIRE(w.settle(w.views.load()).has_value());
        auto const save = [&] {
            return errorOf(shared ? w.settle(w.views.publish(table::AddView{viewNamed("A")}))
                                  : w.settle(w.views.change(table::AddView{viewNamed("A")})));
        };
        w.store->replies.push_back(
            Reply{.result = {}, .failure = std::make_exception_ptr(std::runtime_error{"offline"})});
        CHECK(save() == sentenceAfter(prefix));
        CHECK(log.hold("offline"));
        w.store->replies.push_back(Reply{.result = {}, .failure = std::make_exception_ptr(3)});
        CHECK(save() == sentenceAfter(prefix));
        w.store->replies.push_back(Reply{
            .result = {},
            .failure = std::make_exception_ptr(morph::model::ActionRefusal{"lims.views.full", {}, "too many views"})});
        CHECK(save() == prefix + ": too many views");
        CHECK_FALSE(log.hold("too many views"));
        CHECK(w.views.own().views.empty());
        CHECK(w.views.shared().views.empty());
    }
}

TEST_CASE("covi views: the sentence for a failed save is the catalogue's when it has one",
          "[covi][ui][table][state]") {
    Window w{false};
    w.fixture.session.setTranslations([](std::string_view key, std::string_view locale) -> std::optional<std::string> {
        if (key == "morph.failure.generic" && locale == "en") {
            return "Saving did not work.";
        }
        return std::nullopt;
    });
    REQUIRE(w.settle(w.views.load()).has_value());
    w.store->replies.push_back(Reply{.result = {}, .failure = std::make_exception_ptr(std::runtime_error{"offline"})});
    CHECK(errorOf(w.settle(w.views.change(table::AddView{viewNamed("A")}))) ==
          "Views could not be saved: Saving did not work.");
}

namespace {

Reply conflictReply() {
    return Reply{.result = {.outcome = table::SaveOutcome::Conflict, .revision = "9", .reason = {}}, .failure = {}};
}

}  // namespace

// Spec rule: on Conflict the table reloads and retries with the revision it read, or with kNoDocument when the reload
// finds nothing; only a second Conflict on a kNoDocument retry falls back to an empty `expected`, after one more
// reload. Crossed here with what each reload finds and with both parts.
TEST_CASE("covi views: a second conflict gives up, a conflict then a save succeeds after one reload",
          "[covi][ui][table][state]") {
    SECTION("two conflicts in a row over a stored document") {
        for (bool const shared : {false, true}) {
            INFO(shared);
            Window w{true};
            w.store->stored.insert_or_assign(
                shared ? "shared" : "views",
                table::StoredTableState{.json = R"({"version":1,"views":[]})", .revision = "7"});
            REQUIRE(w.settle(w.views.load()).has_value());
            w.store->replies.push_back(conflictReply());
            w.store->replies.push_back(conflictReply());
            auto const result = shared ? w.settle(w.views.publish(table::AddView{viewNamed("A")}))
                                       : w.settle(w.views.change(table::AddView{viewNamed("A")}));
            CHECK(errorOf(result) == (shared ? "This view could not be published: another window changed them at "
                                               "the same time"
                                             : "Views could not be saved: another window changed them at the same "
                                               "time"));
            CHECK(w.store->savedExpected == std::vector<std::string>{"7", "7"});
        }
    }
    SECTION("three conflicts in a row over nothing") {
        Window w{false};
        REQUIRE(w.settle(w.views.load()).has_value());
        for (int round = 0; round < 3; ++round) {
            w.store->replies.push_back(conflictReply());
        }
        CHECK(errorOf(w.settle(w.views.change(table::AddView{viewNamed("A")}))) ==
              "Views could not be saved: another window changed them at the same time");
        CHECK(w.store->savedExpected == std::vector<std::string>{std::string{table::kNoDocument},
                                                                 std::string{table::kNoDocument}, std::string{}});
    }
    SECTION("one conflict") {
        Window w{false};
        REQUIRE(w.settle(w.views.load()).has_value());
        w.store->replies.push_back(conflictReply());
        CHECK(w.settle(w.views.change(table::AddView{viewNamed("A")})).has_value());
        CHECK(w.views.own().views.size() == 1);
    }
}

TEST_CASE("covi views: a third writer between the reload and the retry is not overwritten",
          "[covi][ui][table][state]") {
    Window w{false};
    REQUIRE(w.settle(w.views.load()).has_value());
    // The first save conflicts; its reload finds nothing; a third writer then stores, so the retry conflicts too.
    w.store->replies.push_back(conflictReply());
    w.store->replies.push_back(conflictReply());
    w.store->loadReplies.emplace_back(std::nullopt);
    w.store->loadReplies.emplace_back(
        table::StoredTableState{.json = R"({"version":1,"views":[{"name":"Third"}]})", .revision = "12"});
    CHECK(w.settle(w.views.change(table::AddView{viewNamed("A")})).has_value());
    // The first retry carries kNoDocument, not an empty `expected`; the one after the second reload names what the
    // third writer stored, so its view is kept.
    CHECK(w.store->savedExpected ==
          std::vector<std::string>{std::string{table::kNoDocument}, std::string{table::kNoDocument}, "12"});
    REQUIRE(w.views.own().views.size() == 2);
    CHECK(w.views.own().views.at(0).name == "Third");
    CHECK(w.views.own().views.at(1).name == "A");
}

TEST_CASE("covi views: a store that answers Conflict over nothing twice still lands the save",
          "[covi][ui][table][state]") {
    Window w{false};
    REQUIRE(w.settle(w.views.load()).has_value());
    w.store->replies.push_back(conflictReply());
    w.store->replies.push_back(conflictReply());
    CHECK(w.settle(w.views.change(table::AddView{viewNamed("A")})).has_value());
    CHECK(w.store->savedExpected ==
          std::vector<std::string>{std::string{table::kNoDocument}, std::string{table::kNoDocument}, std::string{}});
    CHECK(w.views.own().views.size() == 1);
}

TEST_CASE("covi views: a reload after a conflict that finds the stored views unreadable fails the change",
          "[covi][ui][table][state]") {
    struct Case {
        bool shared;
        std::string expected;
    };
    for (Case const& item :
         std::vector<Case>{{.shared = false, .expected = "The saved views could not be read: "},
                           {.shared = true,
                            .expected = "This view could not be published: The saved views could not be "
                                        "read: "}}) {
        INFO(item.shared);
        Window w{true};
        REQUIRE(w.settle(w.views.load()).has_value());
        w.store->replies.push_back(
            Reply{.result = {.outcome = table::SaveOutcome::Conflict, .revision = "9", .reason = {}}, .failure = {}});
        w.store->stored.insert_or_assign(item.shared ? "shared" : "views",
                                         table::StoredTableState{.json = "{{{", .revision = "9"});
        auto const result = item.shared ? w.settle(w.views.publish(table::AddView{viewNamed("A")}))
                                        : w.settle(w.views.change(table::AddView{viewNamed("A")}));
        CHECK(errorOf(result).starts_with(item.expected));
    }
}

TEST_CASE("covi views: a reload after a conflict that fails to load reports the failure", "[covi][ui][table][state]") {
    Window w{false};
    REQUIRE(w.settle(w.views.load()).has_value());
    w.store->replies.push_back(
        Reply{.result = {.outcome = table::SaveOutcome::Conflict, .revision = "9", .reason = {}}, .failure = {}});
    w.store->loadFailures.insert_or_assign("views", std::make_exception_ptr(std::runtime_error{"gone"}));
    CHECK(errorOf(w.settle(w.views.change(table::AddView{viewNamed("A")}))) ==
          sentenceAfter("Views could not be saved"));
}

TEST_CASE("covi views: an operation the document refuses is reported as the part says", "[covi][ui][table][state]") {
    Window w{true};
    REQUIRE(w.settle(w.views.load()).has_value());
    CHECK(errorOf(w.settle(w.views.change(table::RemoveView{"Nope"}))) ==
          table::viewErrorText(table::ViewError::NoSuchView, table::RemoveView{"Nope"}));
    CHECK(errorOf(w.settle(w.views.publish(table::RemoveView{"Nope"}))) ==
          "This view could not be published: " +
              table::viewErrorText(table::ViewError::NoSuchView, table::RemoveView{"Nope"}));
    CHECK(w.store->savedExpected.empty());
}

TEST_CASE("covi views: the default view a mount starts from", "[covi][ui][table][state]") {
    table::ViewsDocument own;
    own.views = {viewNamed("A")};
    SECTION("no default: the stored state as it is") {
        auto const out = morph::ui::stateAtMount(std::nullopt, own);
        CHECK_FALSE(out.has_value());
    }
    SECTION("a default no view bears: the stored state as it is") {
        own.defaultView = "Gone";
        CHECK_FALSE(morph::ui::stateAtMount(std::nullopt, own).has_value());
        table::StateDocument stored;
        stored.view = "Mine";
        auto const out = morph::ui::stateAtMount(stored, own);
        REQUIRE(out.has_value());
        CHECK(out->view == std::optional<std::string>{"Mine"});
        CHECK_FALSE(out->sort.has_value());
    }
    SECTION("a default view and no stored state: the view's arrangement") {
        own.defaultView = "A";
        auto const out = morph::ui::stateAtMount(std::nullopt, own);
        REQUIRE(out.has_value());
        CHECK(out->view == std::optional<std::string>{"A"});
        REQUIRE(out->sort.has_value());
        CHECK(out->sort->front().column == "name");
    }
    SECTION("a stored state keeps its layout; the view's sort and filters only with default-on-mount") {
        own.defaultView = "A";
        table::StateDocument stored;
        stored.view = "Mine";
        auto const kept = morph::ui::stateAtMount(stored, own);
        REQUIRE(kept.has_value());
        CHECK_FALSE(kept->sort.has_value());
        own.defaultOnMount = true;
        auto const taken = morph::ui::stateAtMount(stored, own);
        REQUIRE(taken.has_value());
        REQUIRE(taken->sort.has_value());
        CHECK(taken->sort->front().column == "name");
        CHECK(taken->view == std::optional<std::string>{"Mine"});
    }
}

// Mutation: call the store without `callHost` in `attempt` or `reload` (the save whose reply's handler it runs in
// never settles; the first attempt throws to its caller). The owner probe makes a completion attached off the owner a
// failed check in every build, where only a build with assertions would abort on it.
TEST_CASE("covi views: a store that throws fails the save at whichever step it throws, and the next save lands",
          "[covi][ui][table][state]") {
    for (bool const shared : {false, true}) {
        std::string const prefix = shared ? "This view could not be published" : "Views could not be saved";
        for (char const* const step : {"the save", "the reload after a conflict", "the save after the reload"}) {
            INFO(step << " shared=" << shared);
            LoggedLines const log;
            Window w{true};
            morph::testing::OwnerProbeRecorder const probe{w.fixture.owner.coreExecutor()};
            REQUIRE(w.settle(w.views.load()).has_value());
            std::string thrown = "the store is full";
            if (std::string_view{step} == "the save") {
                w.store->answersBeforeThrow = 0;
            } else {
                w.store->replies.push_back(conflictReply());
                if (std::string_view{step} == "the reload after a conflict") {
                    w.store->throwNextLoad = true;
                    thrown = "the store is closed";
                } else {
                    w.store->answersBeforeThrow = 1;
                }
            }
            auto const save = [&](std::string const& name) {
                return shared ? w.settle(w.views.publishView(viewNamed(name)))
                              : w.settle(w.views.saveView(viewNamed(name)));
            };
            CHECK(errorOf(save("A")) == sentenceAfter(prefix));
            CHECK(log.hold(thrown));
            table::ViewsDocument const& part = shared ? w.views.shared() : w.views.own();
            CHECK(part.views.empty());

            w.store->answersBeforeThrow = -1;
            CHECK(save("B").has_value());
            REQUIRE(part.views.size() == 1);
            CHECK(part.views.front().name == "B");
            CHECK(probe.count("Completion::attach") == 0);
        }
    }
}

TEST_CASE("covi views: a store that throws from load fails the views' load, and the next load reads",
          "[covi][ui][table][state]") {
    LoggedLines const log;
    Window w{false};
    w.store->throwNextLoad = true;
    CHECK(errorOf(w.settle(w.views.load())) == sentenceAfter("The saved views could not be loaded"));
    CHECK(log.hold("the store is closed"));
    CHECK(w.settle(w.views.load()).has_value());
}
