// SPDX-License-Identifier: Apache-2.0
//
// The kept states of a session's tables under random steps, over a store that answers late, refuses, fails, throws or
// answers on another executor. Whatever the order, a table's state answers with the last change made to each part, one
// save per table is out at a time, and each load that was asked for is answered once.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/table/sort.hpp>
#include <morph/table/state_store.hpp>
#include <morph/ui/table_state.hpp>
#include <optional>
#include <random>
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

using Loaded = std::optional<table::StoredTableState>;

// A store that answers when the test says. An answer lands on the session's owner or on another executor.
class LateStore final : public table::ITableStateStore {
public:
    template <typename T>
    struct Asked {
        std::string table;
        std::string json;
        morph::async::Completion<T>::Promise promise;
    };

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the session's owner, then the executor that is not.
    LateStore(morph::exec::IExecutor& owner, morph::exec::IExecutor& other) : _owner{&owner}, _other{&other} {}

    [[nodiscard]] morph::async::Completion<Loaded> load(table::TableStateKey const& key) override {
        return ask(loads, key, {});
    }

    [[nodiscard]] morph::async::Completion<table::SaveResult> save(table::TableStateKey const& key, std::string json,
                                                                   std::string /*expected*/ = {}) override {
        CHECK(std::ranges::none_of(saves, [&](auto const& each) { return each.table == key.table; }));
        return ask(saves, key, json);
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
    std::vector<Asked<Loaded>> loads;
    std::vector<Asked<table::SaveResult>> saves;
    bool throwNext = false;
    bool elsewhere = false;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    template <typename T>
    morph::async::Completion<T> ask(std::vector<Asked<T>>& into, table::TableStateKey const& key,
                                    std::string const& json) {
        if (std::exchange(throwNext, false)) {
            throw std::runtime_error{"the store is closed"};
        }
        auto [completion, promise] = morph::async::Completion<T>::makeSettleable(elsewhere ? _other : _owner);
        into.push_back({.table = key.table, .json = json, .promise = std::move(promise)});
        return std::move(completion);
    }

    morph::exec::IExecutor* _owner;
    morph::exec::IExecutor* _other;
};

// One table: the last change made to each part since the states were last cleared.
struct Shown {
    std::optional<std::string> sort;
    std::optional<std::string> view;
};

struct Answer {
    int times = 0;
    std::optional<Loaded> value;
};

class Steps {
public:
    explicit Steps(std::uint32_t seed) : _random{seed}, _timed{seed % 3 != 0} {
        if (seed % 2 == 0) {
            _states.onSaveFailed([this](table::TableStateKey const& /*key*/, table::SaveResult const& result) {
                CHECK(result.outcome != table::SaveOutcome::Saved);
                ++_failures;
            });
        }
        if (seed % 4 == 0) {
            _states.wordFailures([](std::exception_ptr const& /*error*/) { return std::string{"in words"}; });
        }
    }

    void step() {
        std::size_t const at = below(kTables);
        table::TableStateKey const key = keyOf(at);
        _store->elsewhere = below(3) == 0;
        _store->throwNext = below(12) == 0;
        switch (below(14)) {
            case 0:
            case 1:
                ask(key);
                break;
            case 2:
            case 3:
            case 4:
                change(at);
                break;
            case 5:
            case 6:
                answerLoad(below(3) != 0);
                break;
            case 7:
            case 8:
                answerSave();
                break;
            case 9:
                _states.flush(key);
                break;
            case 10:
                _states.retry();
                break;
            case 11:
                _states.start(key, document(_shown.at(at)));
                break;
            case 12:
                rarer(at);
                break;
            default:
                _h.advance(below(2) == 0 ? 200ms : 600ms);
                break;
        }
        if (below(3) != 0) {
            settle();
        }
    }

    // The store answers everything it is asked from here on: each table's state then answers with its last changes.
    void finish() {
        _store->throwNext = false;
        for (std::size_t at = 0; at < kTables; ++at) {
            ask(keyOf(at));
        }
        for (int round = 0; round < 20; ++round) {
            _states.retry();
            _h.advance(600ms);
            settle();
            while (!_store->loads.empty()) {
                answerLoad(true);
            }
            while (!_store->saves.empty()) {
                answerSave();
            }
            settle();
        }
        for (auto const& answer : _answers) {
            CHECK(answer->times == 1);
        }
        for (std::size_t at = 0; at < kTables; ++at) {
            std::shared_ptr<Answer> const answer = ask(keyOf(at));
            settle();
            REQUIRE(answer->value.has_value());
            Shown const& shown = _shown.at(at);
            if (!shown.sort && !shown.view) {
                continue;
            }
            REQUIRE(answer->value->has_value());
            auto const read = table::readState((*answer->value)->json);
            REQUIRE(read.has_value());
            if (shown.sort) {
                CHECK((read->sort && read->sort->at(0).column == *shown.sort));
            }
            if (shown.view) {
                CHECK(read->view == shown.view);
            }
        }
    }

private:
    static constexpr std::size_t kTables = 2;

    // Not a std distribution, whose numbers differ between standard libraries.
    std::size_t below(std::size_t end) { return _random() % end; }

    static table::TableStateKey keyOf(std::size_t at) {
        return table::TableStateKey{.application = "app",
                                    .model = "Model",
                                    .table = "t" + std::to_string(at),
                                    .qualifier = {},
                                    .part = "state"};
    }

    static table::StateDocument document(Shown const& shown) {
        table::StateDocument out;
        if (shown.sort) {
            out.sort = table::SortChain{table::SortKey{.column = *shown.sort, .dir = table::SortDirection::Ascending}};
        }
        out.view = shown.view;
        return out;
    }

    void settle() {
        for (int round = 0; round < 3; ++round) {
            _other.runAll();
            _h.settle();
        }
    }

    std::shared_ptr<Answer> ask(table::TableStateKey const& key) {
        auto answer = std::make_shared<Answer>();
        _answers.push_back(answer);
        _states.load(key)
            .then([answer](Loaded const& value) {
                ++answer->times;
                answer->value = value;
            })
            .onError([answer](std::exception_ptr const& /*error*/) { ++answer->times; });
        return answer;
    }

    // A table shows its whole arrangement with each change and names the parts that changed.
    void change(std::size_t at) {
        Shown& shown = _shown.at(at);
        std::string const value = "v" + std::to_string(++_values);
        constexpr std::array<StateParts, 4> kParts{StateParts::Sort, StateParts::View,
                                                   StateParts::Sort | StateParts::View,
                                                   StateParts::Layout | StateParts::Filters};
        StateParts const parts = kParts.at(below(kParts.size()));
        if (holds(parts, StateParts::Sort)) {
            shown.sort = value;
        }
        if (holds(parts, StateParts::View)) {
            shown.view = value;
        }
        _states.changed(keyOf(at), document(shown), parts);
    }

    void rarer(std::size_t at) {
        switch (below(3)) {
            case 0:
                _states.clear();
                _shown = {};
                // What was asked for the person before is answered to nobody.
                _store->loads.clear();
                _store->saves.clear();
                break;
            case 1:
                _states.keep(keyOf(at), {.json = table::writeState(document(_shown.at(at))), .revision = "kept"});
                break;
            default: {
                table::StateDocument early;
                _states.keepEarly(keyOf(at), early);
                CHECK((!early.view || early.view == _shown.at(at).view));
                break;
            }
        }
    }

    void answerLoad(bool finds) {
        if (_store->loads.empty()) {
            return;
        }
        std::size_t const at = below(_store->loads.size());
        auto asked = std::move(_store->loads.at(at));
        _store->loads.erase(_store->loads.begin() + static_cast<std::ptrdiff_t>(at));
        if (!finds) {
            asked.promise.reject(std::make_exception_ptr(std::runtime_error{"down"}));
            return;
        }
        constexpr std::array<char const*, 3> kStored{"", "not a state", R"({"version":1})"};
        std::string const json = kStored.at(below(kStored.size()));
        asked.promise.resolve(json.empty() ? Loaded{}
                                           : Loaded{table::StoredTableState{.json = json, .revision = "stored"}});
    }

    void answerSave() {
        if (_store->saves.empty()) {
            return;
        }
        auto asked = std::move(_store->saves.front());
        _store->saves.erase(_store->saves.begin());
        switch (below(4)) {
            case 0:
                asked.promise.reject(std::make_exception_ptr(std::runtime_error{"down"}));
                break;
            case 1:
                asked.promise.resolve(
                    table::SaveResult{.outcome = table::SaveOutcome::Refused, .revision = {}, .reason = "full"});
                break;
            default:
                asked.promise.resolve(
                    table::SaveResult{.outcome = table::SaveOutcome::Saved, .revision = "saved", .reason = {}});
                break;
        }
    }

    std::mt19937 _random;
    bool _timed;
    RowsFixture _h;
    morph::testing::StepExecutor _other;
    std::shared_ptr<LateStore> _store = std::make_shared<LateStore>(_h.owner, _other);
    std::array<Shown, kTables> _shown;
    std::vector<std::shared_ptr<Answer>> _answers;
    int _values = 0;
    int _failures = 0;
    TableStates _states{_store, _h.owner, _timed ? &_h.scheduler : nullptr, 500ms};
};

}  // namespace

// Mutations: in `TableStates::trySave`, save while a save is out; in `load`, answer a table whose change the store
// refused with what the store kept; in `loadFailed`, forget the changes held for the load.
TEST_CASE("table states: whatever the store does, each table's state is its last change", "[ui][table][state]") {
    std::uint32_t const seed = GENERATE(range(1U, 41U));
    CAPTURE(seed);
    Steps steps{seed};
    for (int step = 0; step < 200; ++step) {
        steps.step();
    }
    steps.finish();
}
