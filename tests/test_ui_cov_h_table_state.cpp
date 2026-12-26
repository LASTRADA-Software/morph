// SPDX-License-Identifier: Apache-2.0

// The client side of persisted table state against a server that answers badly (a load that names the wrong number
// of keys, a document that keeps changing, a part that ends early, a store that is always busy) and the kept states
// of a session over a store whose loads and saves a test settles.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/core/registry.hpp>
#include <morph/table/sort.hpp>
#include <morph/table/state_store.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/table_state.hpp>
#include <morph/ui/table_state_model.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ui_table_support.hpp"

namespace {

using namespace std::chrono_literals;
using morph::ui::StateParts;
using morph::ui::TableStates;
using morph::ui::testing::RowsFixture;
namespace table = morph::table;
namespace ui = morph::ui;

// NOLINTNEXTLINE(cert-err58-cpp,bugprone-throwing-static-initialization): a test table; an allocation failure at start-up ends the run either way.
table::TableStateKey const kKey{
    .application = "lims", .model = "Lims_SampleModel", .table = "samples", .qualifier = "samples", .part = "state"};

// What a completion settled with, once the fixture has run what was posted.
template <typename T>
struct Outcome {
    std::optional<T> value;
    std::string failure;
    bool failed = false;
};

template <typename T>
Outcome<T> watch(RowsFixture& h, morph::async::Completion<T> completion) {
    auto out = std::make_shared<Outcome<T>>();
    completion.then([out](T const& got) { out->value = got; }).onError([out](std::exception_ptr const& error) {
        out->failed = true;
        try {
            std::rethrow_exception(error);
        } catch (std::exception const& caught) {
            out->failure = caught.what();
        }
    });
    h.settle();
    return *out;
}

std::string loadedJson(std::vector<ui::TableStateHead> entries) {
    return morph::model::ActionTraits<ui::TableStateLoad>::resultToJson(
        ui::TableStateLoaded{.entries = std::move(entries)});
}

std::string chunkJson(std::string revision, std::string text) {
    return morph::model::ActionTraits<ui::TableStateRead>::resultToJson(
        ui::TableStateChunk{.revision = std::move(revision), .text = std::move(text)});
}

std::string savedJson(table::SaveOutcome outcome, std::string reason = {}) {
    return morph::model::ActionTraits<ui::TableStateSave>::resultToJson(ui::TableStateSaved{
        .result = table::SaveResult{.outcome = outcome, .revision = "r", .reason = std::move(reason)}});
}

ui::TableStateHead found(std::string revision, std::uint64_t size, std::string text) {
    return ui::TableStateHead{.found = true,
                              .revision = std::move(revision),
                              .size = size,
                              .text = std::move(text),
                              .error = {},
                              .deferred = false};
}

// A store whose loads and saves a test settles.
class ScriptedStore final : public table::ITableStateStore {
public:
    explicit ScriptedStore(morph::exec::IExecutor& owner) : _owner{&owner} {}

    [[nodiscard]] morph::async::Completion<std::optional<table::StoredTableState>> load(
        table::TableStateKey const& /*key*/) override {
        if (std::exchange(throwNextLoad, false)) {
            throw std::runtime_error{"the store is closed"};
        }
        auto [completion, promise] =
            morph::async::Completion<std::optional<table::StoredTableState>>::makeSettleable(_owner);
        loads.push_back(std::move(promise));
        return std::move(completion);
    }

    [[nodiscard]] morph::async::Completion<table::SaveResult> save(table::TableStateKey const& /*key*/,
                                                                   std::string json,
                                                                   std::string /*expected*/ = {}) override {
        if (std::exchange(throwNextSave, false)) {
            throw std::runtime_error{"the store is full"};
        }
        auto [completion, promise] = morph::async::Completion<table::SaveResult>::makeSettleable(_owner);
        saved.push_back(std::move(json));
        saves.push_back(std::move(promise));
        return std::move(completion);
    }

    [[nodiscard]] morph::async::Completion<bool> remove(table::TableStateKey const& /*key*/) override {
        auto [completion, promise] = morph::async::Completion<bool>::makeSettleable(_owner);
        promise.resolve(false);
        return std::move(completion);
    }

    [[nodiscard]] morph::async::Completion<table::SaveResult> publish(table::TableStateKey const& /*key*/,
                                                                      table::ViewOperation const& /*operation*/,
                                                                      std::string /*expected*/) override {
        return refusePublish(*_owner);
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): a test double the test steers directly.
    std::vector<morph::async::Completion<std::optional<table::StoredTableState>>::Promise> loads;
    std::vector<morph::async::Completion<table::SaveResult>::Promise> saves;
    std::vector<std::string> saved;
    bool throwNextLoad = false;
    bool throwNextSave = false;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    morph::exec::IExecutor* _owner;
};

table::StateDocument sortedBy(std::string column) {
    table::StateDocument document;
    document.sort =
        table::SortChain{table::SortKey{.column = std::move(column), .dir = table::SortDirection::Ascending}};
    return document;
}

table::StoredTableState storedSortedBy(std::string column) {
    return table::StoredTableState{.json = table::writeState(sortedBy(std::move(column))), .revision = "1"};
}

}  // namespace

TEST_CASE("cov h state client: a load that cannot be read rejects every key it asked for", "[covh][ui][state]") {
    struct Case {
        char const* what;
        std::string reply;  // empty: the call fails
        std::string message;
    };
    for (Case const& item : std::vector<Case>{
             {.what = "an answer for fewer keys", .reply = loadedJson({}), .message = "answered 0 entries for 1 keys"},
             {.what = "an answer that is no load", .reply = "not json", .message = ""},
             {.what = "a call that fails", .reply = "", .message = "it failed"},
             {.what = "a key the server refused",
              .reply = loadedJson({ui::TableStateHead{.found = false,
                                                      .revision = {},
                                                      .size = 0,
                                                      .text = {},
                                                      .error = "key out of bounds",
                                                      .deferred = false}}),
              .message = "key out of bounds"},
         }) {
        INFO(item.what);
        RowsFixture h;
        ui::PreferencesTableStateStore store{h.dispatcher, h.owner};
        auto const outcome = [&] {
            auto completion = store.load(kKey);
            h.settle();
            REQUIRE(h.dispatcher.count("load") == 1);
            if (item.reply.empty()) {
                h.dispatcher.fail(h.dispatcher.last("load"));
            } else {
                h.dispatcher.reply(h.dispatcher.last("load"), item.reply);
            }
            return watch(h, std::move(completion));
        }();
        CHECK(outcome.failed);
        CHECK(outcome.failure.contains(item.message));
    }
}

TEST_CASE("cov h state client: a document that keeps changing, or ends early, fails its load", "[covh][ui][state]") {
    {
        RowsFixture h;
        ui::PreferencesTableStateStore store{h.dispatcher, h.owner};
        auto completion = store.load(kKey);
        std::size_t answered = 0;
        for (int round = 0; round < 12; ++round) {
            h.settle();
            if (h.dispatcher.count("load") > answered) {
                ++answered;
                h.dispatcher.reply(h.dispatcher.last("load"), loadedJson({found("r1", 10, "abc")}));
                h.settle();
                h.dispatcher.reply(h.dispatcher.last("read"), chunkJson("r2", "xyz"));
            }
        }
        auto const outcome = watch(h, std::move(completion));
        CHECK(outcome.failed);
        CHECK(outcome.failure.contains("kept changing"));
        CHECK(h.dispatcher.count("load") == 9);
    }
    {
        RowsFixture h;
        ui::PreferencesTableStateStore store{h.dispatcher, h.owner};
        auto completion = store.load(kKey);
        h.settle();
        h.dispatcher.reply(h.dispatcher.last("load"), loadedJson({found("r1", 10, "abc")}));
        h.settle();
        h.dispatcher.reply(h.dispatcher.last("read"), chunkJson("r1", ""));
        auto const outcome = watch(h, std::move(completion));
        CHECK(outcome.failed);
        CHECK(outcome.failure.contains("ended before its size"));
    }
    {
        RowsFixture h;
        ui::PreferencesTableStateStore store{h.dispatcher, h.owner};
        auto completion = store.load(kKey);
        h.settle();
        h.dispatcher.reply(h.dispatcher.last("load"), loadedJson({found("r1", 6, "abc")}));
        h.settle();
        h.dispatcher.reply(h.dispatcher.last("read"), chunkJson("r1", "def"));
        auto const outcome = watch(h, std::move(completion));
        REQUIRE(outcome.value.has_value());
        REQUIRE(outcome.value->has_value());
        CHECK((*outcome.value)->json == "abcdef");
    }
}

TEST_CASE("cov h state client: a store that is always busy is asked until the bound, with or without a timer",
          "[covh][ui][state]") {
    RowsFixture h;
    ui::PreferencesTableStateStore store{h.dispatcher, h.owner};
    auto completion = store.save(kKey, R"({"version":1})");
    std::size_t sent = 0;
    for (int round = 0; round < 200; ++round) {
        h.settle();
        if (h.dispatcher.count("save") > sent) {
            sent = h.dispatcher.count("save");
            h.dispatcher.reply(h.dispatcher.last("save"),
                               savedJson(table::SaveOutcome::Refused, std::string{ui::kTableStateUploadsBusy}));
        }
    }
    auto const outcome = watch(h, std::move(completion));
    REQUIRE(outcome.value.has_value());
    CHECK(outcome.value->outcome == table::SaveOutcome::Refused);
    CHECK(outcome.value->reason == ui::kTableStateUploadsBusy);
    CHECK(h.dispatcher.count("save") == 101);
}

TEST_CASE("cov h state client: a save whose answer cannot be read rejects it", "[covh][ui][state]") {
    RowsFixture h;
    ui::PreferencesTableStateStore store{h.dispatcher, h.owner};
    auto completion = store.save(kKey, R"({"version":1})");
    h.settle();
    h.dispatcher.reply(h.dispatcher.last("save"), "nonsense");
    auto const outcome = watch(h, std::move(completion));
    CHECK(outcome.failed);
}

TEST_CASE("cov h state session: a load that fails and is asked again settles from what the second load finds",
          "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    auto first = watch(h, states.load(kKey));
    REQUIRE(store->loads.size() == 1);
    store->loads.at(0).reject(std::make_exception_ptr(std::runtime_error{"down"}));
    h.settle();
    CHECK_FALSE(states.kept(kKey).has_value());
    auto second = states.load(kKey);
    h.settle();
    REQUIRE(store->loads.size() == 2);
    store->loads.at(1).resolve(storedSortedBy("name"));
    auto const outcome = watch(h, std::move(second));
    REQUIRE(outcome.value.has_value());
    REQUIRE(outcome.value->has_value());
    states.changed(kKey, table::StateDocument{}, StateParts::Layout);
    h.settle();
    REQUIRE(store->saved.size() == 1);
    CHECK(store->saved.front().contains("\"name\""));  // the base is what the second load found
}

// Mutation: save the held change over nothing once the load fails (what the store holds of the other parts is lost).
TEST_CASE("cov h state session: a change waits while loads fail, and is saved over what a later load finds",
          "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    states.changed(kKey, sortedBy("name"), StateParts::Sort);  // starts the load, holds the change
    h.settle();
    REQUIRE(store->loads.size() == 1);
    CHECK(store->saved.empty());
    store->loads.at(0).reject(std::make_exception_ptr(std::runtime_error{"down"}));
    h.settle();
    CHECK(store->saved.empty());
    auto again = states.load(kKey);  // the entry is still not known: asks again
    h.settle();
    REQUIRE(store->loads.size() == 2);
    store->loads.at(1).reject(std::make_exception_ptr(std::runtime_error{"still down"}));
    auto const outcome = watch(h, std::move(again));
    CHECK(outcome.failed);
    CHECK(outcome.failure.contains("still down"));
    CHECK(store->saved.empty());
    states.retry();
    h.settle();
    REQUIRE(store->loads.size() == 3);
    store->loads.at(2).resolve(std::nullopt);
    h.settle();
    REQUIRE(store->saved.size() == 1);
    CHECK(store->saved.front().contains("\"name\""));
}

TEST_CASE("cov h state session: keeping a state during its load, and starting one that is not settled",
          "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    auto pending = states.load(kKey);
    h.settle();
    REQUIRE(store->loads.size() == 1);
    states.start(kKey, sortedBy("c3"));  // not settled: nothing to start
    states.start(
        table::TableStateKey{.application = "lims", .model = "m", .table = "other", .qualifier = "q", .part = "state"},
        sortedBy("c3"));
    states.keep(kKey, storedSortedBy("name"));  // the load is still out
    CHECK(states.kept(kKey).has_value());
    store->loads.at(0).resolve(storedSortedBy("id"));
    auto const outcome = watch(h, std::move(pending));
    REQUIRE(outcome.value.has_value());
    REQUIRE(outcome.value->has_value());
    CHECK((*outcome.value)->json.contains("\"name\""));  // what was kept stays
}

TEST_CASE(
    "cov h state session: flushing a clean state saves nothing, and a refused save with no handler is kept quiet",
    "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    states.flush(kKey);  // an unknown key
    states.keep(kKey, storedSortedBy("name"));
    states.flush(kKey);  // known, settled, clean
    h.settle();
    CHECK(store->saved.empty());
    states.changed(kKey, sortedBy("id"), StateParts::Sort);
    h.settle();
    REQUIRE(store->saved.size() == 1);
    store->saves.at(0).resolve(
        table::SaveResult{.outcome = table::SaveOutcome::Refused, .revision = {}, .reason = "no"});
    h.settle();
    CHECK(states.kept(kKey)->json.contains("\"name\""));  // the refused save leaves the kept copy
    states.flush(kKey);
    h.settle();
    CHECK(store->saved.size() == 1);
}

// Mutation: call the store's `load` without `callHost` (the first load throws to its caller, and the second joins a
// read that is not running).
TEST_CASE("cov h state session: a store that throws from load fails that load, and the next one reads again",
          "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    store->throwNextLoad = true;
    auto first = states.load(kKey);
    auto joined = states.load(kKey);  // waits for the same read
    auto const outcome = watch(h, std::move(first));
    CHECK(outcome.failed);
    CHECK(outcome.failure == "the store is closed");
    auto const joinedOutcome = watch(h, std::move(joined));
    CHECK(joinedOutcome.failed);

    auto again = states.load(kKey);
    h.settle();
    REQUIRE(store->loads.size() == 1);
    store->loads.at(0).resolve(storedSortedBy("name"));
    auto const found = watch(h, std::move(again));
    REQUIRE(found.value.has_value());
    REQUIRE(found.value->has_value());
    CHECK((*found.value)->json.contains("\"name\""));
}

// Mutation: save the held change over nothing once the load throws.
TEST_CASE("cov h state session: a change waiting for a load that throws is saved once a load answers",
          "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    store->throwNextLoad = true;
    states.changed(kKey, sortedBy("name"), StateParts::Sort);
    h.settle();
    CHECK(store->saved.empty());
    states.retry();
    h.settle();
    REQUIRE(store->loads.size() == 1);
    store->loads.at(0).resolve(std::nullopt);
    h.settle();
    REQUIRE(store->saved.size() == 1);
    CHECK(store->saved.front().contains("\"name\""));
}

// Mutation: call the store's `save` without `callHost` (`saving` stays set and nothing is ever saved again).
TEST_CASE("cov h state session: a store that throws from save is a save that failed, and the next change is saved",
          "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    std::vector<std::string> reasons;
    states.onSaveFailed([&reasons](table::TableStateKey const&, table::SaveResult const& result) {
        reasons.push_back(result.reason);
    });
    auto loaded = states.load(kKey);
    store->loads.at(0).resolve(std::nullopt);
    static_cast<void>(watch(h, std::move(loaded)));
    store->throwNextSave = true;
    states.changed(kKey, sortedBy("name"), StateParts::Sort);
    h.settle();
    CHECK(store->saved.empty());
    CHECK(reasons == std::vector<std::string>{"the store is full"});

    states.changed(kKey, sortedBy("id"), StateParts::Sort);
    h.settle();
    REQUIRE(store->saved.size() == 1);
    CHECK(store->saved.front().contains("\"id\""));
}

namespace {

/// Throws from `bind` or from `execute` while told to, and goes to the fixture's dispatcher otherwise.
class ThrowingDispatcher final : public ui::Dispatcher {
public:
    explicit ThrowingDispatcher(ui::Dispatcher& inner) : _inner{&inner} {}
    [[nodiscard]] std::shared_ptr<ui::ModelChannel> bind(std::string const& typeId, morph::bridge::BindSharing sharing,
                                                         std::string const& key) override {
        if (throwBind) {
            throw std::runtime_error{"bind threw"};
        }
        return std::make_shared<Channel>(*this, _inner->bind(typeId, sharing, key));
    }
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): a test double the test steers directly.
    bool throwBind = false;
    bool throwExecute = false;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    class Channel final : public ui::ModelChannel {
    public:
        Channel(ThrowingDispatcher& of, std::shared_ptr<ui::ModelChannel> inner)
            : _of{&of}, _inner{std::move(inner)} {}
        [[nodiscard]] morph::async::Completion<std::string> execute(std::string const& action, std::string const& body,
                                                                    ui::CallOptions options) override {
            if (_of->throwExecute) {
                throw std::runtime_error{"execute threw"};
            }
            return _inner->execute(action, body, std::move(options));
        }

    private:
        ThrowingDispatcher* _of;
        std::shared_ptr<ui::ModelChannel> _inner;
    };
    ui::Dispatcher* _inner;
};

}  // namespace

TEST_CASE("cov h state client: every call settles when the dispatcher throws, and the next one is sent",
          "[covh][ui][state]") {
    RowsFixture h;
    ThrowingDispatcher dispatcher{h.dispatcher};
    ui::PreferencesTableStateStore store{dispatcher, h.owner};
    dispatcher.throwBind = true;
    CHECK(watch(h, store.load(kKey)).failure == "bind threw");
    dispatcher.throwBind = false;
    dispatcher.throwExecute = true;
    CHECK(watch(h, store.load(kKey)).failure == "execute threw");
    CHECK(watch(h, store.save(kKey, R"({"version":1})")).failure == "execute threw");
    CHECK(watch(h, store.remove(kKey)).failure == "execute threw");
    CHECK(watch(h, store.publish(kKey, table::RemoveView{.name = "A"}, {})).failure == "execute threw");

    dispatcher.throwExecute = false;
    auto completion = store.load(kKey);
    h.settle();
    REQUIRE(h.dispatcher.count("load") == 1);
    h.dispatcher.reply(h.dispatcher.last("load"), loadedJson({found("r1", 6, "abc")}));
    // The rest of a long document is asked for inside the reply's handler.
    dispatcher.throwExecute = true;
    auto const completed = watch(h, std::move(completion));
    CHECK(completed.failure == "execute threw");
}

// Mutation: answer a load from the kept copy whatever is on its way (the table opens with the arrangement before the
// change, and its next save mixes the two); forget a change the store refused (nothing is sent on `retry`).
TEST_CASE("cov h state session: a change not saved yet is what a table opened again shows, and is sent again",
          "[covh][ui][state]") {
    RowsFixture h;
    auto store = std::make_shared<ScriptedStore>(h.owner);
    TableStates states{store, h.owner, nullptr, 500ms};
    states.keep(kKey, storedSortedBy("name"));
    states.changed(kKey, sortedBy("id"), StateParts::Sort);
    h.settle();
    REQUIRE(store->saved.size() == 1);
    auto const shown = [&] {
        auto const outcome = watch(h, states.load(kKey));
        REQUIRE(outcome.value.has_value());
        REQUIRE(outcome.value->has_value());
        return (*outcome.value)->json;
    };
    CHECK(shown().contains("\"id\""));  // its save is not answered yet
    store->saves.at(0).reject(std::make_exception_ptr(std::runtime_error{"disconnected"}));
    h.settle();
    CHECK(shown().contains("\"id\""));
    CHECK(store->saved.size() == 1);
    states.retry();  // the connection is back
    h.settle();
    REQUIRE(store->saved.size() == 2);
    CHECK(store->saved.back().contains("\"id\""));
    store->saves.at(1).resolve(table::SaveResult{.outcome = table::SaveOutcome::Saved, .revision = "2", .reason = {}});
    h.settle();
    states.retry();
    h.settle();
    CHECK(store->saved.size() == 2);
}
